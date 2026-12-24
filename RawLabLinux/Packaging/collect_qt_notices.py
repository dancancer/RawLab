#!/usr/bin/env python3
"""Write licenses/qt-<version>/, the notices make_appdir.py needs, from the official source archives.

Run this after changing QT_VERSION in RawLabLinux/build.sh, and check the result in. The ICU version is the suffix of
libicudata.so in the Qt installation. Example: collect_qt_notices.py 6.11.3 73.2
"""

from __future__ import annotations

import hashlib
import json
import re
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

from make_appdir import QT_MODULES

# Tests, and code for other systems or for modules that are not packaged.
SKIP = re.compile(r"/(testlib|testinternal|cocoa|gradle|android|wasm|D3D12MemoryAllocator|wintab|sqlite)/")
RULE = "=" * 100


def download(url: str, path: Path) -> str:
    urllib.request.urlretrieve(url, path)
    return f"{url}\n    SHA-256 {hashlib.sha256(path.read_bytes()).hexdigest()}"


def read(path: Path) -> str:
    text = path.read_bytes().decode("utf-8", errors="replace")
    return "\n".join(line.rstrip() for line in text.splitlines()).strip("\n")


def notices(source: Path) -> dict[str, list[str]]:
    """Licence text -> the components that use it."""
    found: dict[str, list[str]] = {}
    for path in sorted(source.glob("**/qt_attribution.json")):
        if SKIP.search(str(path)):
            continue
        entries = json.loads(path.read_text(encoding="utf-8"), strict=False)
        for entry in entries if isinstance(entries, list) else [entries]:
            files = [path.parent / name for name in [entry.get("LicenseFile"), *entry.get("LicenseFiles", [])] if name]
            if not files:  # The standard text applies.
                licenses = source / path.relative_to(source).parts[0] / "LICENSES"
                files = [licenses / f"{name}.txt" for name in re.split(" AND | OR ", entry["LicenseId"])]
            title = [entry["Name"], entry.get("Version"), f"({entry['License']})", entry.get("Homepage")]
            holders = entry.get("Copyright") or read(path.parent / entry["CopyrightFile"])
            holders = [line.strip() for line in (holders if isinstance(holders, list) else holders.split("\n"))]
            component = "\n    ".join([" ".join(filter(None, title)), *filter(None, holders)])
            found.setdefault("\n\n".join(map(read, files)), []).append(component)
    return found


def main() -> None:
    qt, icu = sys.argv[1:]
    out = Path(__file__).resolve().parent / f"licenses/qt-{qt}"
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        base = f"https://download.qt.io/archive/qt/{qt[:qt.rindex('.')]}/{qt}/submodules"
        origins = []
        for module in QT_MODULES:
            archive = work / f"{module}-everywhere-src-{qt}.tar.xz"
            origins.append(download(f"{base}/{archive.name}", archive))
            with tarfile.open(archive) as tar:
                tar.extractall(work, (m for m in tar if re.search("/(src|util|LICENSES)/", m.name)), filter="data")
        icu_origin = download(
            f"https://raw.githubusercontent.com/unicode-org/icu/release-{icu.replace('.', '-')}/icu4c/LICENSE",
            out / f"ICU-{icu}-LICENSE.txt")
        parts = [f"Third-party code and data in Qt {qt}\n\n"
                 "Written by RawLabLinux/Packaging/collect_qt_notices.py from the qt_attribution.json files in\n"
                 + "\n".join(origins) + "\n"
                 f"The text for the ICU {icu} libraries that come with Qt is from\n{icu_origin}\n\n"
                 "Each text below applies to the components named above it."]
        parts += ["\n".join([RULE, *components, "-" * 100, text]) for text, components in notices(work).items()]
        (out / "ThirdPartyNotices.txt").write_text("\n\n".join(parts) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
