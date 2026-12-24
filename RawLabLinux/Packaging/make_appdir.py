#!/usr/bin/env python3
"""Collect RawLab, Qt and the data files into an AppDir, then verify that it is self-contained."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP_ID = "io.raw_lab.RawLab"

# Libraries every desktop provides and that must match its drivers, C library or display server.
# Subset of https://github.com/AppImage/pkg2appimage/blob/master/excludelist that we can reach.
SYSTEM_LIBS = frozenset("""
ld-linux-x86-64.so.2 ld-linux-aarch64.so.1 libc.so.6 libdl.so.2 libm.so.6 libpthread.so.0 libresolv.so.2
librt.so.1 libstdc++.so.6 libgcc_s.so.1 libGL.so.1 libEGL.so.1 libGLESv2.so.2 libGLX.so.0 libOpenGL.so.0
libGLdispatch.so.0 libdrm.so.2 libgbm.so.1 libX11.so.6 libX11-xcb.so.1 libxcb.so.1 libICE.so.6 libSM.so.6
libwayland-client.so.0 libfontconfig.so.1 libfreetype.so.6 libexpat.so.1 libz.so.1
libudev.so.1 libdbus-1.so.3
""".split())

# Qt plugins the app can use. platformthemes/libqgtk3.so is left out on purpose: it would load the
# desktop's GTK next to our GLib.
QT_PLUGINS = (
    "platforms/libqxcb.so", "platforms/libqwayland.so", "platforms/libqoffscreen.so",
    "platformthemes/libqxdgdesktopportal.so",
    "platforminputcontexts/libcomposeplatforminputcontextplugin.so",
    "platforminputcontexts/libibusplatforminputcontextplugin.so",
    "imageformats/libqjpeg.so", "tls/libqopensslbackend.so",
    "xcbglintegrations/libqxcb-egl-integration.so", "xcbglintegrations/libqxcb-glx-integration.so",
    "wayland-shell-integration/libxdg-shell.so",
    "wayland-graphics-integration-client/libqt-plugin-wayland-egl.so",
    "wayland-decoration-client/libadwaita.so", "wayland-decoration-client/libbradient.so",
)
# QtQuick.Controls pulls in every style; the app always selects Basic.
UNUSED_QML = re.compile(r"^QtQuick/Controls/(Fusion|Imagine|Material|Universal|FluentWinUI3)(/|$)")

# Same relative paths as the source tree: CatalogRepository and DevelopWorker look them up that way.
DATA_DIRS = (
    "Shared/BundledLooks", "Shared/AnalogAssets", "RawLabMac/Resources/FilmIcons",
    "RawLabMac/Resources/MasterRecipeIcons", "RawLabMac/Resources/MasterRecipes",
    "lutools/third_party/lensfun",
)
LICENSES = ("LICENSE", "LICENSE-RAWLAB-ANALOG-EXCEPTION", "docs/reference/licensing.md",
            "RawLabLinux/ThirdPartyNotices.md")


# From fetch-ai-runtime.sh. The core loads plugins from the ort-plugins folder next to itself.
AI_PLUGIN = "ort-plugins/libonnxruntime_providers_webgpu.so"
AI_LICENSES = {"LICENSE": "ONNX-Runtime-LICENSE", "ThirdPartyNotices.txt": "ONNX-Runtime-ThirdPartyNotices.txt",
               "WebGPU-LICENSE": "ONNX-Runtime-WebGPU-LICENSE",
               "WebGPU-ThirdPartyNotices.txt": "ONNX-Runtime-WebGPU-ThirdPartyNotices.txt"}
# Newer official ONNX Runtime builds report the CPU, a device ID and the program path to this host by default.
TELEMETRY_HOST = b"events.data.microsoft.com"


def run(*args: str | Path, **kw) -> str:
    return subprocess.run([str(a) for a in args], check=True, text=True, stdout=subprocess.PIPE, **kw).stdout


def is_elf(path: Path) -> bool:
    if path.is_symlink() or not path.is_file():
        return False
    with path.open("rb") as handle:
        return handle.read(4) == b"\x7fELF"


def dynamic(path: Path) -> tuple[list[str], str]:
    out = run("readelf", "-d", path)
    needed = re.findall(r"\(NEEDED\).*\[(.+)\]", out)
    runpath = re.search(r"\((?:RUNPATH|RPATH)\).*\[(.*)\]", out)
    return needed, runpath.group(1) if runpath else ""


def install(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)  # Follows symlinks, so libfoo.so.1 arrives as a real file.


def ldconfig_paths() -> dict[str, Path]:
    arch = {"x86_64": "x86-64", "aarch64": "AArch64"}[os.uname().machine]
    found: dict[str, Path] = {}
    for line in run("/sbin/ldconfig", "-p").splitlines():
        match = re.match(r"\s+(\S+) \((.*)\) => (\S+)", line)
        if match and arch in match[2]:
            found.setdefault(match[1], Path(match[3]))
    return found


def copy_libraries(usr: Path, qt: Path, core: Path) -> None:
    system = ldconfig_paths()
    folders = [core, qt / "lib", *(Path(d) for d in os.environ.get("LD_LIBRARY_PATH", "").split(":") if d)]
    missing = set()
    pending = [p for p in usr.rglob("*") if is_elf(p)]
    while pending:
        for name in dynamic(pending.pop())[0]:
            target = usr / "lib" / name
            if name in SYSTEM_LIBS or target.exists():
                continue
            source = next((d / name for d in folders if (d / name).exists()), system.get(name))
            if source is None:
                missing.add(name)
                continue
            install(source, target)
            pending.append(target)
    if missing:
        sys.exit("install the packages that provide: " + " ".join(sorted(missing)))


def set_runpaths(usr: Path, patchelf: list[str]) -> None:
    for path in usr.rglob("*"):
        if is_elf(path):
            up = os.path.relpath(usr / "lib", path.parent)
            want = "$ORIGIN" if up == "." else f"$ORIGIN/{up}"
            if dynamic(path)[1] != want:
                subprocess.run([*patchelf, "--set-rpath", want, str(path)], check=True)


def verify(appdir: Path) -> None:
    usr = appdir / "usr"
    errors = []
    for path in usr.rglob("*"):
        if path.is_symlink():
            errors.append(f"unexpected symlink {path.relative_to(appdir)}")
        if not is_elf(path):
            continue
        rel = path.relative_to(appdir)
        needed, runpath = dynamic(path)
        if not runpath.startswith("$ORIGIN") or ":" in runpath:
            errors.append(f"{rel}: RUNPATH {runpath!r}")
        errors += [f"{rel}: needs {n}, which is neither bundled nor a system library"
                   for n in needed if n not in SYSTEM_LIBS and not (usr / "lib" / n).exists()]
        if path.name in SYSTEM_LIBS:
            errors.append(f"{rel}: system library must not be bundled")
        if TELEMETRY_HOST in path.read_bytes():
            errors.append(f"{rel}: uploads usage statistics to Microsoft; pin a version without it")
    # These files are not in git, so a fresh checkout silently misses them.
    looks = usr / "Shared/BundledLooks"
    bad = [look["fileName"] for look in json.loads((looks / "catalog.json").read_text())
           if not (looks / look["fileName"]).exists()
           or hashlib.sha256((looks / look["fileName"]).read_bytes()).hexdigest() != look["sha256"]]
    recipes = list((usr / "RawLabMac/Resources/MasterRecipes").glob("*.cube"))
    if bad or len(recipes) < 14:
        errors.append(f"look files are missing or changed ({bad}, {len(recipes)} recipes); run scripts/assets/prepare.py")
    if errors:
        sys.exit("\n".join(errors))
    versions = {v for p in usr.rglob("*") if is_elf(p)
                for v in re.findall(r"GLIBC_(2\.\d+)", run("objdump", "-T", p))}
    print(f"AppDir ok, needs glibc {max(versions, key=lambda v: int(v.split('.')[1]))}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True, help="built rawlab binary")
    parser.add_argument("--core", type=Path, required=True, help="directory with libsony2fuji.so")
    parser.add_argument("--qt", type=Path, required=True, help="Qt prefix")
    parser.add_argument("--gphoto", type=Path, help="directory with libgphoto2.so.6 and its driver folders")
    parser.add_argument("--ai-runtime", type=Path, help="folder from fetch-ai-runtime.sh, for a core with AI denoise")
    parser.add_argument("--appdir", type=Path, required=True)
    parser.add_argument("--patchelf", default="patchelf", help="patchelf command line")
    args = parser.parse_args()

    usr = args.appdir / "usr"
    install(args.app, usr / "bin/rawlab")
    cli = args.core / "bin/sony2fuji"
    install(cli if cli.exists() else args.core / "sony2fuji", usr / "bin/sony2fuji")
    (usr / "bin/qt.conf").write_text("[Paths]\nPrefix = ..\nPlugins = plugins\nQmlImports = qml\n")

    for plugin in QT_PLUGINS:
        install(args.qt / "plugins" / plugin, usr / "plugins" / plugin)
    imports = json.loads(run(args.qt / "libexec/qmlimportscanner", "-rootPath", ROOT / "RawLabLinux/Qml",
                             "-importPath", args.qt / "qml"))
    for module in imports:
        rel = module.get("relativePath")
        if module["type"] == "module" and not rel and module["name"] != "RawLabLinux":
            sys.exit(f"QML module {module['name']} is not in {args.qt}")
        if module["type"] != "module" or not rel or UNUSED_QML.match(rel):
            continue
        for source in (args.qt / "qml" / rel).iterdir():
            if source.is_file():
                install(source, usr / "qml" / rel / source.name)

    if args.gphoto:
        install(args.gphoto / "libgphoto2.so.6", usr / "lib/libgphoto2.so.6")
        for folder in ("libgphoto2", "libgphoto2_port"):
            for source in (args.gphoto / folder).glob("*/*.so"):
                install(source, usr / "lib" / folder / source.name)
        for driver in ("libgphoto2/ptp2.so", "libgphoto2_port/usb1.so"):
            if not (usr / "lib" / driver).exists():
                sys.exit(f"{driver} is not in {args.gphoto}: USB cameras would not work")

    core_has_ai = "libonnxruntime.so.1" in dynamic(args.core / "libsony2fuji.so")[0]
    if core_has_ai != bool(args.ai_runtime):
        sys.exit("the core has AI denoise, set RAWLAB_ONNXRUNTIME_ROOT" if core_has_ai
                 else "RAWLAB_ONNXRUNTIME_ROOT is set, but the core was built without AI denoise")
    if args.ai_runtime:
        install(args.ai_runtime / AI_PLUGIN, usr / "lib" / AI_PLUGIN)
        install(args.ai_runtime / "lib/libonnxruntime.so.1", usr / "lib/libonnxruntime.so.1")
        for source, name in AI_LICENSES.items():
            install(args.ai_runtime / source, usr / "share/doc/rawlab" / name)

    for data in DATA_DIRS:
        shutil.copytree(ROOT / data, usr / data, dirs_exist_ok=True)
    install(ROOT / "Shared/master-recipes.json", usr / "Shared/master-recipes.json")
    for text in LICENSES:
        install(ROOT / text, usr / "share/doc/rawlab" / Path(text).name)

    packaging = ROOT / "RawLabLinux/Packaging"
    install(packaging / "AppRun", args.appdir / "AppRun")
    install(packaging / f"{APP_ID}.desktop", args.appdir / f"{APP_ID}.desktop")
    install(packaging / f"{APP_ID}.desktop", usr / f"share/applications/{APP_ID}.desktop")
    install(packaging / f"{APP_ID}.png", args.appdir / f"{APP_ID}.png")
    install(packaging / f"{APP_ID}.png", usr / f"share/icons/hicolor/256x256/apps/{APP_ID}.png")

    copy_libraries(usr, args.qt, args.core)
    subprocess.run(["strip", "--strip-unneeded", usr / "bin/rawlab", usr / "bin/sony2fuji",
                    usr / "lib/libsony2fuji.so"], check=True)
    set_runpaths(usr, shlex.split(args.patchelf))
    verify(args.appdir)


if __name__ == "__main__":
    main()
