#!/usr/bin/env python3
"""Write RawLab-Linux-<version>-third-party-sources.tar for an AppImage from build-appimage.sh.

Usage: collect_sources.py <AppImage> <out-dir>, on Linux and in the checkout that the AppImage was built from.
The archive holds the source of every LGPL, GPL and MPL part. The list comes from the licence texts in the AppImage and
from the pins in this repository; a part that the tables below do not know stops the script. Downloads are kept in
RAWLAB_SOURCE_ARCHIVE_CACHE and RAWLAB_HDR_SOURCE_CACHE, the same folders as for the core build.
"""

from __future__ import annotations

import argparse
import hashlib
import http.client
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path
from typing import NamedTuple

from make_appdir import AI_LICENSES, AI_PLUGIN, BUILT_DEPS, LICENSES, QT_MODULES, ROOT

LAUNCHPAD = "https://launchpad.net/ubuntu/+archive/primary/+sourcefiles"
COPYLEFT = re.compile(r"GPL|MPL|CDDL|EPL|EUPL")

# Ubuntu source package -> licence of the files that we carry. Packaging scripts, tools and tests in the same source
# package can have another licence; they are not in the AppImage.
UBUNTU = {
    "brotli": "MIT",
    "e2fsprogs": "MIT",
    # The GCC runtime exception covers programs combined with libgomp. We also pass on the library file itself, and for
    # that the exception says nothing, so plain GPLv3 applies.
    "gcc-12": "GPL-3.0-or-later WITH GCC-exception-3.1",
    "gcc-14": "GPL-3.0-or-later WITH GCC-exception-3.1",
    "glib2.0": "LGPL-2.1-or-later",
    "icu": "Unicode-DFS-2016",
    "keyutils": "LGPL-2.0-or-later",
    "krb5": "MIT",
    "lcms2": "MIT",
    "lensfun": "LGPL-3.0-only",
    "libexif": "LGPL-2.1-or-later",
    "libgphoto2": "LGPL-2.1-or-later, some camera drivers GPL-2.0-or-later or GPL-3.0-or-later",
    "libjpeg-turbo": "IJG, BSD-3-Clause, Zlib",
    "libtool": "LGPL-2.0-or-later WITH Libtool-exception",  # libltdl
    "libusb-1.0": "LGPL-2.1-or-later",
    "libxcb": "MIT",
    "libxkbcommon": "MIT",
    "libxml2": "MIT",
    "libzstd": "BSD-3-Clause",  # Offered under GPL-2.0 as well; we take the BSD licence.
    "openssl": "Apache-2.0",
    "pcre2": "BSD-3-Clause",
    "pcre3": "BSD-3-Clause",
    "wayland": "MIT",
    "xcb-util": "MIT",
    "xcb-util-cursor": "MIT",
    "xcb-util-image": "MIT",
    "xcb-util-keysyms": "MIT",
    "xcb-util-renderutil": "MIT",
    "xcb-util-wm": "MIT",
    "xz-utils": "public domain",
}
# These packages also build GPL or LGPL files. The licence above holds only for this one.
UBUNTU_ONLY = {"e2fsprogs": "lib/libcom_err.so.2", "lcms2": "lib/liblcms2.so.2", "xz-utils": "lib/liblzma.so.5"}
# 在 Ubuntu 22.04 打包环境中按固定源码归档编译的上游库及其许可证。
BUILT_LICENCES = {
    "lensfun": "LGPL-3.0-only",
    "libgphoto2": "LGPL-2.1-or-later, some camera drivers GPL-2.0-or-later or GPL-3.0-or-later",
}
# Entry of licenses/core in the AppImage -> licence.
CORE = {
    "LibRaw-COPYRIGHT": "LGPL-2.1-only", "LibRaw-LICENSE.LGPL": "LGPL-2.1-only", "LibRaw-LICENSE.CDDL": "LGPL-2.1-only",
    "LibRaw-X3F-BSD.txt": "BSD-3-Clause", "OpenCV": "Apache-2.0", "OpenCV-LICENSE": "Apache-2.0",
    "X3F-Dependencies.txt": "check_known reads the licence of every crate", "x3f-rust": "MIT OR Apache-2.0",
    "dng-sdk": "Adobe DNG SDK, BSD-3-Clause, Apache-2.0, MIT", "lcms2": "MIT", "libde265": "LGPL-3.0-or-later",
    "libheif": "LGPL-3.0-or-later", "libjpeg-turbo": "IJG, BSD-3-Clause, Zlib", "libspng": "BSD-2-Clause, libpng-2.0",
    "libtiff": "libtiff", "libultrahdr": "Apache-2.0, MIT", "nlohmann-JSON-MIT.txt": "MIT", "pugixml": "MIT",
    "sqlite3": "public domain", "wavelib-COPYRIGHT": "BSD-3-Clause",
    "nikon-he": "part of RawLab's own source",
}

# AppImage launcher tag -> SHA-256 of its source. That names and pins libfuse and squashfuse itself.
LAUNCHER_SHA256 = {"20251108": "4c4f6df4647c9f01f871d7edd3716d8aeeffda9d22ffbebe3fccd95a6ab52c95"}

# ONNX Runtime is MIT but contains Eigen (MPL-2.0): the archive that both binaries were built with (cmake/deps.txt), the
# patches applied to it, and two files that Microsoft derived from it. They are the same in the plugin's release.
# For another version, look for "Mozilla" in the sources of both.
_ORT = "https://raw.githubusercontent.com/microsoft/onnxruntime/v1.28.3"
_EIGEN = "1d8b82b0740839c0de7f1242a3585e3390ff5f33"
ORT_MPL = {("1.28.3", "0.2.1"): {
    f"https://github.com/eigen-mirror/eigen/archive/{_EIGEN}/eigen-{_EIGEN}.zip":
        "6a60d76351f97132669daeeb721d6bf14b008101883ad2d687a3201c5c461eb0",
    f"{_ORT}/cmake/patches/eigen/s390x-build.patch":
        "6d41f4504f665bc591336c668a1aa16ffc5e0f02fe9c2f9c46c6f5660b54c849",
    f"{_ORT}/cmake/patches/eigen/s390x-build-werror.patch":
        "a1a7b0ca8382cb00542587b6bc725f59abd59ad5bb491825f7876ad6e344ef0b",
    f"{_ORT}/include/onnxruntime/core/platform/EigenNonBlockingThreadPool.h":
        "030b6c3d8ff11add5ecb5d5d148facb60e6567fefea7e5b8ef54f55ee3f5e916",
    f"{_ORT}/include/onnxruntime/core/platform/Barrier.h":
        "536e79c70c3f9420209793aeff41d923f174b9803fb5872b8bd356859a5abc18",
}}


class Component(NamedTuple):
    folder: str  # In the archive.
    title: str
    licence: str
    used: list[str]  # Files in the AppImage, below usr/.
    files: list[Path]


def digest(path: Path) -> str:
    with path.open("rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def download(url: str, path: Path) -> None:
    """Launchpad and GitHub answer 503 now and then, so try again before giving up."""
    partial = path.with_name(f"{path.name}.part-{os.getpid()}")
    request = urllib.request.Request(url, headers={"User-Agent": "curl/8"})
    path.parent.mkdir(parents=True, exist_ok=True)
    for attempt in range(1, 5):
        try:
            with urllib.request.urlopen(request, timeout=120) as response, partial.open("wb") as output:
                while block := response.read(1 << 20):
                    output.write(block)
                # read() does not report a connection that ends early.
                if (length := response.headers["Content-Length"]) and output.tell() != int(length):
                    raise OSError(f"got {output.tell()} of {length} bytes")
            partial.replace(path)
            return
        except (OSError, http.client.HTTPException) as error:
            partial.unlink(missing_ok=True)
            if attempt == 4:
                sys.exit(f"cannot download {url}: {error}")
            time.sleep(attempt * 3)


def fetch(url: str, sha256: str, caches: list[Path], name: str = "") -> Path:
    name = name or url.rsplit("/", 1)[1]
    for folder in caches:
        if (folder / name).is_file() and digest(folder / name) == sha256:
            return folder / name
    path = caches[0] / name
    download(url, path)
    if digest(path) != sha256:
        path.unlink()
        sys.exit(f"checksum mismatch: {url} is not {sha256}")
    return path


def cache_folders() -> list[Path]:
    """Our own downloads first, then the folders that the core build fills."""
    cache = Path(os.environ.get("RAWLAB_SOURCE_ARCHIVE_CACHE") or ROOT / ".cache/shared")
    hdr = Path(os.environ.get("RAWLAB_HDR_SOURCE_CACHE") or cache)
    return [cache / "linux-package-sources", cache, cache / "macos-sources", hdr / "hdr-codecs"]


def parse_sources(text: str) -> dict[tuple[str, str], list[str]]:
    """licenses/SOURCES.txt from make_appdir.py -> (source package, version) -> files in the AppImage."""
    found: dict[tuple[str, str], list[str]] = {}
    files = None
    for line in text.split("\n\n", 1)[1].splitlines():
        if re.fullmatch(r"\S+ \S+", line):
            files = None
        elif match := re.fullmatch(r"  https://launchpad\.net/ubuntu/\+source/([^/\s]+)/(\S+)", line):
            files = found.setdefault((match[1], match[2]), [])
        elif line.startswith("  ") and files is not None:
            files.append(line.strip())
        else:
            sys.exit(f"SOURCES.txt has a line that does not fit: {line!r}")
    if not found or not all(found.values()):
        sys.exit("SOURCES.txt names no files for a package")
    return found


def parse_built_sources(text: str) -> dict[str, tuple[str, str, str, list[str]]]:
    """licenses/BUILT-SOURCES.txt -> name -> (version, url, sha256, used_files)."""
    found: dict[str, tuple[str, str, str, list[str]]] = {}
    current: str | None = None
    for line in text.split("\n\n", 1)[1].splitlines():
        if match := re.fullmatch(r"(\S+) (\S+)", line):
            current = match[1]
            found[current] = (match[2], "", "", [])
        elif current and line.startswith("  https://") and not found[current][1]:
            ver, _, sha, used = found[current]
            found[current] = (ver, line.strip(), sha, used)
        elif current and (match := re.fullmatch(r"  SHA-256 ([0-9a-f]{64})", line)) and not found[current][2]:
            ver, url, _, used = found[current]
            found[current] = (ver, url, match[1], used)
        elif current and line.startswith("  ") and found[current][1] and found[current][2]:
            found[current][3].append(line.strip())
        else:
            sys.exit(f"BUILT-SOURCES.txt has a line that does not fit: {line!r}")
    if not found or not all(url and sha and used for _, url, sha, used in found.values()):
        sys.exit("BUILT-SOURCES.txt is incomplete")
    return found


def check_known(doc: Path) -> None:
    """Every licence text in the AppImage stands for a part. Stop at the first ones that nobody has looked at."""
    known = {Path(name).name for name in LICENSES} | set(AI_LICENSES.values()) | {"licenses"}
    unknown = [entry.name for entry in doc.iterdir() if entry.name not in known]
    allowed_lic = r"SOURCES\.txt|BUILT-SOURCES\.txt|ubuntu|built|common-licenses|core|qt-.+|appimage-runtime-.+"
    unknown += [f"licenses/{entry.name}" for entry in (doc / "licenses").iterdir()
                if not re.fullmatch(allowed_lic, entry.name)]
    unknown += [f"licenses/core/{entry.name}" for entry in (doc / "licenses/core").iterdir() if entry.name not in CORE]
    packages = parse_sources((doc / "licenses/SOURCES.txt").read_text())
    unknown += [f"Ubuntu source package {source}" for source, _ in packages if source not in UBUNTU]
    unknown += [f"{name} from the Ubuntu source package {source}" for (source, _), used in packages.items()
                for name in used if name != UBUNTU_ONLY.get(source, name)]
    built_txt = doc / "licenses/BUILT-SOURCES.txt"
    built_dir = doc / "licenses/built"
    if built_txt.exists() or built_dir.exists():
        if not (built_txt.is_file() and built_dir.is_dir()):
            sys.exit("BUILT-SOURCES.txt and licenses/built must appear together")
        built = parse_built_sources(built_txt.read_text(encoding="utf-8"))
        unknown += [f"built library {name}" for name in built
                    if name not in BUILT_LICENCES or name not in BUILT_DEPS]
        unknown += [f"licenses/built/{entry.name}" for entry in built_dir.iterdir() if entry.name not in built]
        for name, (ver, url, sha, _) in built.items():
            pin = BUILT_DEPS.get(name)
            if pin and (ver != pin["version"] or url != pin["url"] or sha != pin["sha256"]):
                unknown.append(f"built library {name} {ver} does not match pinned {pin['version']}")
    # A crate that names no licence has "None" or nothing in the brackets.
    crates = re.findall(r"^(\S+ \d+\.\S+) \((.*)\)$",
                        (doc / "licenses/core/X3F-Dependencies.txt").read_text(encoding="utf-8"), re.MULTILINE)
    if not crates:
        sys.exit("X3F-Dependencies.txt lists no Rust crates")
    unknown += [f"Rust crate {name} ({licence})" for name, licence in crates
                if licence in ("", "None") or COPYLEFT.search(licence)]
    if unknown:
        sys.exit("collect_sources.py does not know whether the source of these must be supplied:\n  "
                 + "\n  ".join(sorted(unknown)))


def add_ubuntu(doc: Path, caches: list[Path]) -> list[Component]:
    components = []
    for (source, version), used in sorted(parse_sources((doc / "licenses/SOURCES.txt").read_text()).items()):
        if not COPYLEFT.search(UBUNTU[source]):
            continue
        # The .dsc covers the other files but has no pin, so it is never taken from the cache.
        dsc = caches[0] / f"{source}_{version.split(':')[-1]}.dsc"  # File names leave out the epoch.
        download(f"{LAUNCHPAD}/{source}/{version}/{dsc.name}", dsc)
        text = dsc.read_text(encoding="utf-8")
        if not {f"Source: {source}", f"Version: {version}"} <= set(text.splitlines()):
            sys.exit(f"{dsc.name} is not the source of {source} {version}")
        listed = re.search(r"^Checksums-Sha256:\s*\n((?: .+\n)+)(?=\S)", text, re.MULTILINE)  # Up to the next field.
        pins = re.findall(r"^ ([0-9a-f]{64}) \d+ ([^/\s]+)$", listed[1] if listed else "", re.MULTILINE)
        if not listed or len(pins) != len(listed[1].splitlines()):
            sys.exit(f"{dsc.name} has no complete SHA-256 list")
        files = [fetch(f"{LAUNCHPAD}/{source}/{version}/{name}", sha256, caches) for sha256, name in pins]
        components.append(Component(f"ubuntu/{source}", f"{source} {version}", UBUNTU[source], used, [dsc, *files]))
    return components


def add_built(doc: Path, caches: list[Path]) -> list[Component]:
    built_txt = doc / "licenses/BUILT-SOURCES.txt"
    if not built_txt.is_file():
        return []
    components = []
    for name, (version, url, sha256, used) in sorted(parse_built_sources(built_txt.read_text(encoding="utf-8")).items()):
        licence = BUILT_LICENCES[name]
        if not COPYLEFT.search(licence):
            continue
        archive_name = f"{name}-{version}.tar.gz" if url.endswith(".tar.gz") else url.rsplit("/", 1)[1]
        components.append(Component(f"built/{name}", f"{name} {version}", licence, used,
                                    [fetch(url, sha256, caches, archive_name)]))
    return components


def add_qt(doc: Path, caches: list[Path]) -> list[Component]:
    folders = [folder for folder in (doc / "licenses").iterdir() if folder.name.startswith("qt-")]
    if len(folders) != 1:
        sys.exit(f"expected the licence texts of one Qt version, found {len(folders)}")
    version = folders[0].name.removeprefix("qt-")
    # collect_qt_notices.py wrote down the archives that it read, with their checksums.
    pins = dict(re.findall(r"^(https://download\.qt\.io/\S+)\n +SHA-256 ([0-9a-f]{64})$",
                           (folders[0] / "ThirdPartyNotices.txt").read_text(encoding="utf-8"), re.MULTILINE))
    names = {url.rsplit("/", 1)[1] for url in pins}
    if names != {f"{module}-everywhere-src-{version}.tar.xz" for module in QT_MODULES}:
        sys.exit(f"the Qt {version} notices name other source archives: {sorted(names)}")
    return [Component("qt", f"Qt {version}", "LGPL-3.0-only",
                      ["lib/libQt6*.so.6", "plugins/", "qml/"],
                      [fetch(url, sha256, caches) for url, sha256 in sorted(pins.items())])]


def add_core(doc: Path, caches: list[Path]) -> list[Component]:
    notices = " ".join((doc / "ThirdPartyNotices.md").read_text(encoding="utf-8").split())
    libraw = json.loads((ROOT / "lutools/cmake/libraw/manifest.json").read_text())
    codecs = json.loads((ROOT / "lutools/cmake/hdr-codec-dependencies.json").read_text())
    pins = {"LibRaw": [libraw["libraw"], libraw["libraw_cmake"]],
            **{name: [pin] for name, pin in codecs.items() if isinstance(pin, dict) and "archive" in pin}}
    parts = {entry.name.split("-")[0]: CORE[entry.name] for entry in (doc / "licenses/core").iterdir()
             if COPYLEFT.search(CORE[entry.name])}
    components = []
    for name, licence in sorted(parts.items()):
        if name not in pins:
            sys.exit(f"collect_sources.py does not know where the source of {name} in the core is pinned")
        title = f"{name} {pins[name][0]['version']}"
        if f"| {title} " not in notices:
            sys.exit(f"this checkout builds {title}, but the notices in the AppImage name another version")
        components.append(Component(f"core/{name}", title, licence, ["lib/libsony2fuji.so", "bin/sony2fuji"],
                                    [fetch(a["url"], a["sha256"], caches, a["archive"]) for a in pins[name]]))
    return components


def add_ai_runtime(doc: Path, caches: list[Path]) -> list[Component]:
    if not any((doc / name).exists() for name in AI_LICENSES.values()):
        return []
    script = (ROOT / "RawLabLinux/Packaging/fetch-ai-runtime.sh").read_text(encoding="utf-8")
    versions = tuple(re.search(rf"^{name}_VERSION=(\S+)$", script, re.MULTILINE)[1] for name in ("ORT", "WEBGPU"))
    notices = " ".join((doc / "ThirdPartyNotices.md").read_text(encoding="utf-8").split())
    if f"ONNX Runtime {versions[0]} " not in notices or f"WebGPU plugin {versions[1]} " not in notices:
        sys.exit(f"this checkout uses ONNX Runtime {versions}, but the notices in the AppImage name another version")
    if versions not in ORT_MPL:
        sys.exit(f"collect_sources.py does not know the MPL parts of ONNX Runtime {versions}")
    return [Component("onnxruntime", f"Eigen in ONNX Runtime {versions[0]} and its WebGPU plugin {versions[1]}",
                      "MPL-2.0", ["lib/libonnxruntime.so.1", f"lib/{AI_PLUGIN}"],
                      [fetch(url, sha256, caches) for url, sha256 in ORT_MPL[versions].items()])]


def add_launcher(doc: Path, caches: list[Path]) -> list[Component]:
    tags = [match[1] for entry in (doc / "licenses").iterdir()
            if (match := re.fullmatch(r"appimage-runtime-(.+)\.txt", entry.name))]
    if len(tags) != 1 or tags[0] not in LAUNCHER_SHA256:
        sys.exit(f"collect_sources.py does not know the source of the AppImage launcher {tags}")
    name = f"type2-runtime-{tags[0]}.tar.gz"
    source = fetch(f"https://github.com/AppImage/type2-runtime/archive/refs/tags/{tags[0]}.tar.gz",
                   LAUNCHER_SHA256[tags[0]], caches, name)
    with tarfile.open(source) as tar:
        script = tar.extractfile(f"type2-runtime-{tags[0]}/scripts/common/install-dependencies.sh").read().decode()
    pins = re.findall(r'^wget "?([^\s"]+)"?\necho "([0-9a-f]{64})  ', script, re.MULTILINE)
    if len(pins) != 2 or len(pins) != script.count("wget "):
        sys.exit(f"{name} fetches its libraries in a new way; check add_launcher")
    # GitHub calls the squashfuse archive just 0.5.2.tar.gz.
    files = [fetch(url, sha256, caches, re.sub(r"^(?=\d)", url.split("/")[4] + "-", url.rsplit("/", 1)[1]))
             for url, sha256 in pins]
    return [Component("appimage-launcher", f"AppImage launcher {tags[0]} with libfuse and squashfuse",
                      "MIT; libfuse LGPL-2.1-only; squashfuse BSD-2-Clause", ["the start of the AppImage file itself"],
                      [source, *files])]


def readme(version: str, components: list[Component]) -> str:
    lines = [f"""# Third-party source code for RawLab-Linux-{version}-x86_64.AppImage

This archive holds the source code of the LGPL, GPL and MPL parts of the AppImage, in the versions that the AppImage
contains. Parts under licences such as MIT, BSD, Apache-2.0 or zlib are not included; `ThirdPartyNotices.md` and
`licenses/SOURCES.txt` in the AppImage link to them. This command unpacks both, with all licence texts:

    ./RawLab-Linux-{version}-x86_64.AppImage --appimage-extract 'usr/share/doc/rawlab/*'

RawLab's own source code is `RawLab-{version}-source.tar.gz` on the same page,
https://github.com/dancancer/RawLab/releases/tag/v{version}. It also contains:

- the changes to LibRaw (`lutools/cmake/patch-libraw.cmake`, `lutools/cmake/libraw*`, `lutools/third_party/libraw`,
  `lutools/third_party/rawspeed-camera-calibration.inc`) and the Nikon HE decoder (`lutools/third_party/nikon_he`)
- the script that builds the core with LibRaw, libheif and libde265 (`lutools/platform/linux/verify-headless.sh`)
- the scripts that build the app and the AppImage (`RawLabLinux/build.sh`, `RawLabLinux/Packaging`)

## Using a changed library

1. Unpack the AppImage with `--appimage-extract`.
2. Replace the file in `squashfs-root/usr/lib`.
3. Let it find the other libraries in that folder: `patchelf --set-rpath '$ORIGIN' <file>`.
4. Start `squashfs-root/AppRun`.

Folders below `ubuntu/` are Ubuntu source packages: `dpkg-source -x <name>.dsc` unpacks one with Ubuntu's patches, and
`dpkg-buildpackage -b` builds it. Folders below `built/` are unmodified upstream source archives built with CMake or
`./configure` in the Ubuntu 22.04 packaging environment (`RawLabLinux/Packaging/build-ubuntu22-appimage.sh`). The Qt
libraries are the official binaries. RawLab changes only the library search path (RUNPATH) of these files. LibRaw,
libheif and libde265 are built into RawLab's core, so a change needs a new build of the core. `scripts/docker` in the
launcher's source builds the launcher.

## Contents
"""]
    for part in components:
        lines += [f"### {part.folder}/", "", f"{part.title} ({part.licence})", "", "Source of:", "",
                  *(f"- {name}" for name in part.used), "", "Files, with SHA-256:", "",
                  *(f"- `{path.name}`\n  {digest(path)}" for path in part.files), ""]
    return "\n".join(lines)


def write_archive(path: Path, top: str, files: dict[str, Path | bytes]) -> None:
    """Same files, same bytes: sorted names, no owner, and one fixed time (tar warns about 1970)."""
    partial = path.with_name(path.name + ".part")
    with tarfile.open(partial, "w", format=tarfile.USTAR_FORMAT) as tar:
        for name, content in sorted(files.items()):
            entry = tarfile.TarInfo(f"{top}/{name}")
            entry.mtime = 315532800  # 1980-01-01
            entry.size = len(content) if isinstance(content, bytes) else content.stat().st_size
            with io.BytesIO(content) if isinstance(content, bytes) else content.open("rb") as handle:
                tar.addfile(entry, handle)
    partial.replace(path)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("appimage", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    match = re.fullmatch(r"RawLab-Linux-(.+)-x86_64\.AppImage", args.appimage.name)
    if not match:
        sys.exit(f"{args.appimage.name} is not named RawLab-Linux-<version>-x86_64.AppImage")

    with tempfile.TemporaryDirectory() as work:
        subprocess.run([args.appimage.resolve(), "--appimage-extract", "usr/share/doc/rawlab/*"], cwd=work, check=True,
                       stdout=subprocess.DEVNULL)
        doc = Path(work, "squashfs-root/usr/share/doc/rawlab")
        check_known(doc)
        caches = cache_folders()
        components = [part for add in (add_ubuntu, add_built, add_qt, add_core, add_ai_runtime, add_launcher)
                      for part in add(doc, caches)]

    files: dict[str, Path | bytes] = {f"{part.folder}/{path.name}": path for part in components for path in part.files}
    files["README.md"] = readme(match[1], components).encode()
    top = f"RawLab-Linux-{match[1]}-third-party-sources"
    args.out.mkdir(parents=True, exist_ok=True)
    archive = args.out / f"{top}.tar"
    write_archive(archive, top, files)
    for part in components:
        print(f"{sum(path.stat().st_size for path in part.files) / 1e6:7.1f} MB  {part.folder}: {part.title}")
    print(f"{digest(archive)}  {archive.name}  {archive.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
