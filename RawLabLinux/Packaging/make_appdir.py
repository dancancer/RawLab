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
DEFAULT_MAX_GLIBC = "2.35"
DEFAULT_MAX_GLIBCXX = "3.4.30"
DEFAULT_MAX_CXXABI = "1.3.13"
CI_TRIAL_MAX_GLIBC = "2.39"
CI_TRIAL_MAX_GLIBCXX = "3.4.32"
CI_TRIAL_MAX_CXXABI = "1.3.15"
CI_TRIAL_NOTICE = "WARNING: --ci-trial-host-abi: 只用于检查，不能发布 (CI trial build only; do not distribute)"

# Libraries every desktop provides and that must match its drivers, C library or display server.
# Subset of https://github.com/AppImage/pkg2appimage/blob/master/excludelist that we can reach.
SYSTEM_LIBS = frozenset("""
ld-linux-x86-64.so.2 ld-linux-aarch64.so.1 libc.so.6 libdl.so.2 libm.so.6 libpthread.so.0 libresolv.so.2
librt.so.1 libstdc++.so.6 libgcc_s.so.1 libGL.so.1 libEGL.so.1 libGLESv2.so.2 libGLX.so.0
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
# Qt's TLS plugin opens these at run time, so no NEEDED entry names them. The AI model download uses HTTPS.
RUNTIME_LIBS = ("libssl.so.3", "libcrypto.so.3")
# RawLab only lists cameras on USB ports. lumix is Wi-Fi only; ax203, tp6801 and st2205 are picture frames on other
# ports; docupen is a pen scanner. Without them the package loses 27 libraries, among them curl, GnuTLS and libgd.
UNUSED_CAMERA_DRIVERS = frozenset({"lumix", "ax203", "tp6801", "st2205", "docupen"})
# QtQuick.Controls pulls in every style; the app always selects Basic.
UNUSED_QML = re.compile(r"^QtQuick/Controls/(Fusion|Imagine|Material|Universal|FluentWinUI3)(/|$)")

# Same relative paths as the source tree: CatalogRepository and DevelopWorker look them up that way.
DATA_DIRS = (
    "Shared/BundledLooks", "Shared/AnalogAssets", "RawLabMac/Resources/FilmIcons",
    "RawLabMac/Resources/MasterRecipeIcons", "RawLabMac/Resources/MasterRecipes",
    "lutools/third_party/lensfun",
)
# 数据目录里仅用于素材生成或离线校验的非运行文件，打包时排除（许可证与归属声明不受影响）。
NON_RUNTIME_DATA_PATTERNS = (
    "generated-*.md",
    "generated-look-*.json",
    "prompts.json",
    "pack_manifest.json",
    "diffusion_manifest.json",
)
FORBIDDEN_PACKAGE_SUFFIXES = frozenset({".h", ".hpp", ".a", ".o", ".la", ".pc", ".cmake", ".prl"})
BUILD_PATH_RE = re.compile(rb"(?:/home|/Users|/Volumes|/srv)/[A-Za-z0-9._/@+\-]+")
SELF_BUILT_ELFS = ("bin/rawlab", "bin/sony2fuji", "lib/libsony2fuji.so")
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
DATA_FILES = ("Shared/master-recipes.json",)
LICENSES = ("LICENSE", "LICENSE-RAWLAB-ANALOG-EXCEPTION", "docs/reference/licensing.md",
            "RawLabLinux/ThirdPartyNotices.md")
# Texts for code inside the core that the core build does not collect itself.
CORE_LICENSES = {
    "RawLabMac/Resources/Licenses/LibRaw-COPYRIGHT": "LibRaw-COPYRIGHT",
    "RawLabMac/Resources/Licenses/LibRaw-LICENSE.LGPL": "LibRaw-LICENSE.LGPL",
    "RawLabMac/Resources/Licenses/LibRaw-LICENSE.CDDL": "LibRaw-LICENSE.CDDL",
    "RawLabMac/Resources/Licenses/LibRaw-X3F-BSD.txt": "LibRaw-X3F-BSD.txt",
    "lutools/third_party/nikon_he/README.md": "nikon-he/README.md",
    "lutools/third_party/nikon_he/LICENSE.LGPL-2.1": "nikon-he/LICENSE.LGPL-2.1",
    "lutools/third_party/nlohmann/LICENSE.MIT": "nlohmann-JSON-MIT.txt",
}
# 系统自带包版本偏旧时从上游官方源码按固定版本与 SHA-256 编译的运行库。
BUILT_DEPS = {
    "lensfun": {
        "version": "0.3.4",
        "url": "https://github.com/lensfun/lensfun/archive/refs/tags/v0.3.4.tar.gz",
        "sha256": "dafb39c08ef24a0e2abd00d05d7341b1bf1f0c38bfcd5a4c69cf5f0ecb6db112",
        "match": re.compile(r"^lib/liblensfun\.so\."),
        "required_texts": ("lgpl-3.0.txt", "gpl-3.0.txt", "cc-by-sa-3.0.txt", "README.md"),
    },
    "libgphoto2": {
        "version": "2.5.31",
        "url": "https://github.com/gphoto/libgphoto2/releases/download/v2.5.31/libgphoto2-2.5.31.tar.xz",
        "sha256": "8fc7bf40f979459509b87dd4ff1aae9b6c1c2b4724d37db576081eec15406ace",
        "match": re.compile(r"^lib/libgphoto2(?:_port)?(?:\.so\.|/)"),
        "required_texts": ("COPYING", "COPYING.LIB", "AUTHORS", "README.md"),
    },
}
# The Qt source archives that collect_qt_notices.py reads.
QT_MODULES = ("qtbase", "qtdeclarative", "qtsvg", "qtwayland")

# From fetch-ai-runtime.sh. The core loads plugins from the ort-plugins folder next to itself.
AI_PLUGIN = "ort-plugins/libonnxruntime_providers_webgpu.so"
AI_LICENSES = {"LICENSE": "ONNX-Runtime-LICENSE", "ThirdPartyNotices.txt": "ONNX-Runtime-ThirdPartyNotices.txt",
               "WebGPU-LICENSE": "ONNX-Runtime-WebGPU-LICENSE",
               "WebGPU-ThirdPartyNotices.txt": "ONNX-Runtime-WebGPU-ThirdPartyNotices.txt"}
# Newer official ONNX Runtime builds report the CPU, a device ID and the program path to this host by default.
TELEMETRY_HOST = b"events.data.microsoft.com"
# RawLab itself and the AI runtime. main() copies their texts.
OWN_FILES = ("bin/rawlab", "bin/sony2fuji", "lib/libsony2fuji.so", "lib/libonnxruntime.so.1", f"lib/{AI_PLUGIN}")
VERSIONED_SYMBOL_RE = re.compile(r"\(?(GLIBC|GLIBCXX|CXXABI)_(\d+(?:\.\d+)+)\)?\s+(\S+)\s*$")


def parse_version(text: str) -> tuple[int, ...]:
    return tuple(int(part) for part in text.split("."))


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


ORIGINS: dict[Path, Path] = {}  # Every installed file -> where it came from, for collect_licenses.


def install(src: Path, dst: Path) -> None:
    ORIGINS[dst] = src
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


def copy_libraries(usr: Path, qt: Path, core: Path, built_deps: Path | None = None) -> None:
    system = ldconfig_paths()
    extra = [built_deps / "lib"] if built_deps else []
    folders = [core, qt / "lib", *extra, *(Path(d) for d in os.environ.get("LD_LIBRARY_PATH", "").split(":") if d)]
    missing = set()
    pending = [*RUNTIME_LIBS, *(name for p in usr.rglob("*") if is_elf(p) for name in dynamic(p)[0])]
    while pending:
        name = pending.pop()
        target = usr / "lib" / name
        if name in SYSTEM_LIBS or target.exists():
            continue
        source = next((d / name for d in folders if (d / name).exists()), system.get(name))
        if source is None:
            missing.add(name)
            continue
        install(source, target)
        pending += dynamic(target)[0]
    if missing:
        sys.exit("install the packages that provide: " + " ".join(sorted(missing)))


def set_runpaths(usr: Path, patchelf: list[str]) -> None:
    for path in usr.rglob("*"):
        if is_elf(path):
            up = os.path.relpath(usr / "lib", path.parent)
            want = "$ORIGIN" if up == "." else f"$ORIGIN/{up}"
            if dynamic(path)[1] != want:
                subprocess.run([*patchelf, "--set-rpath", want, str(path)], check=True)


def add_qt_licenses(qt: Path, out: Path) -> set[str]:
    """Copy the checked-in texts for this Qt version and return the names of the Qt files they cover."""
    version = (qt / "lib/libQt6Core.so.6").resolve().name.removeprefix("libQt6Core.so.")
    texts = ROOT / f"RawLabLinux/Packaging/licenses/qt-{version}"
    if not texts.is_dir():
        sys.exit(f"no licence texts for Qt {version}: {texts} is missing, run collect_qt_notices.py")
    shutil.copytree(texts, out / texts.name)
    install(ROOT / "lutools/third_party/lensfun/lgpl-3.0.txt", out / texts.name / "LGPL-3.0.txt")
    covered = {Path(file["fileName"]).name for module in QT_MODULES
               for file in json.loads((qt / f"sbom/{module}-{version}.spdx.json").read_text())["files"]
               if "LGPL-3.0-only" in file["licenseConcluded"]}
    return covered | {library.name for text in texts.glob("ICU-*-LICENSE.txt")
                      for library in (qt / "lib").glob(f"libicu*.so.{text.name.split('-')[1]}")}


def add_built_licenses(built_deps: Path | None, files: dict[Path, str], out: Path) -> set[Path]:
    """复制自编上游库的许可证文本并写出 BUILT-SOURCES.txt，返回已覆盖的源文件路径集合。"""
    if not built_deps or not files:
        return set()
    grouped: dict[str, list[Path]] = {}
    for source, rel in files.items():
        for comp, spec in BUILT_DEPS.items():
            if spec["match"].search(rel):
                grouped.setdefault(comp, []).append(source)
                break
    if not grouped:
        return set()
    lines = ["Libraries built from pinned upstream source archives. Packaging changes only their RUNPATH.", ""]
    covered: set[Path] = set()
    for comp in sorted(grouped):
        spec = BUILT_DEPS[comp]
        doc_dir = built_deps / "share/doc" / comp
        missing_texts = [t for t in spec["required_texts"] if not (doc_dir / t).is_file()]
        if missing_texts:
            sys.exit(f"missing licence texts for built {comp} in {doc_dir}: {', '.join(missing_texts)}")
        for text_name in spec["required_texts"]:
            install(doc_dir / text_name, out / "built" / comp / text_name)
        owned = sorted(grouped[comp], key=lambda p: files[p])
        covered.update(owned)
        lines += [f"{comp} {spec['version']}", f"  {spec['url']}", f"  SHA-256 {spec['sha256']}",
                  *(f"  {files[p]}" for p in owned)]
    (out / "BUILT-SOURCES.txt").write_text("\n".join(lines) + "\n")
    return covered


def add_ubuntu_licenses(files: dict[Path, str], out: Path) -> set[Path]:
    """Copy the texts of the installed packages that own these files; return the files with a known licence."""
    if not files:
        return set()
    # Older packages list /lib/... although /lib now points to /usr/lib.
    paths = {str(path).removeprefix(prefix): path for path in files for prefix in ("", "/usr")}
    found = subprocess.run(["dpkg", "-S", *paths], text=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout
    packages: dict[str, list[Path]] = {}
    for package, path in re.findall(r"^([^\s,]+): (/.+)$", found, re.MULTILINE):
        packages.setdefault(package, []).append(paths[path])
    known = set()
    sources = ["Files from Ubuntu packages, and where their source code is. Packaging changes only the library search",
               "path (RUNPATH) of these files. ThirdPartyNotices.md lists the sources of everything else.", ""]
    for package, owned in sorted(packages.items()):
        name = package.split(":")[0]
        text = Path("/usr/share/doc", name, "copyright")
        if not text.exists():
            continue
        known.update(owned)
        install(text, out / f"ubuntu/{name}.txt")
        for common in re.findall(r"/usr/share/common-licenses/([\w.+-]*\w)", text.read_text(errors="replace")):
            install(Path("/usr/share/common-licenses", common), out / "common-licenses" / common)
        version, source, source_version = run(
            "dpkg-query", "-W", "-f", "${Version} ${source:Package} ${source:Version}", package).split()
        sources += [f"{name} {version}", f"  https://launchpad.net/ubuntu/+source/{source}/{source_version}",
                    *(f"  {files[path]}" for path in owned)]
    (out / "SOURCES.txt").write_text("\n".join(sources) + "\n")
    return known


def collect_licenses(usr: Path, qt: Path, core: Path, built_deps: Path | None = None) -> None:
    """Fill share/doc/rawlab/licenses, and stop when a bundled program or library has no known licence."""
    out = usr / "share/doc/rawlab/licenses"
    shutil.copytree(core / "licenses", out / "core")
    shutil.copytree(core / "x3f-rust-licenses", out / "core/x3f-rust")
    install(core / "x3f-licenses.txt", out / "core/X3F-Dependencies.txt")
    for text, name in CORE_LICENSES.items():
        install(ROOT / text, out / "core" / name)

    qt = qt.resolve()
    built_root = built_deps.resolve() if built_deps else None
    qt_files, built_files, system_files = {}, {}, {}
    for path in sorted(p for p in usr.rglob("*") if is_elf(p)):
        name, source = str(path.relative_to(usr)), ORIGINS[path].resolve()
        if name in OWN_FILES:
            continue
        if source.is_relative_to(qt):
            qt_files[source] = name
        elif built_root and source.is_relative_to(built_root):
            built_files[source] = name
        else:
            system_files[source] = name
    covered = add_qt_licenses(qt, out)
    built_owned = add_built_licenses(built_root, built_files, out)
    owned = add_ubuntu_licenses(system_files, out)
    unknown = [f"  {name} from {source}" for source, name in qt_files.items() if source.name not in covered]
    unknown += [f"  {name} from {source}" for source, name in built_files.items() if source not in built_owned]
    unknown += [f"  {name} from {source}" for source, name in system_files.items() if source not in owned]
    if unknown:
        sys.exit("the licence of these files is not known; system libraries must come from installed packages:\n"
                 + "\n".join(unknown))


def install_appdir_metadata(appdir: Path, packaging: Path) -> None:
    """安装 AppDir 顶层入口、桌面描述文件与图标（.DirIcon 必须为真实文件，避免缩略图工具不跟随符号链接）。"""
    usr = appdir / "usr"
    install(packaging / "AppRun", appdir / "AppRun")
    install(packaging / f"{APP_ID}.desktop", appdir / f"{APP_ID}.desktop")
    install(packaging / f"{APP_ID}.desktop", usr / f"share/applications/{APP_ID}.desktop")
    install(packaging / f"{APP_ID}.png", appdir / f"{APP_ID}.png")
    install(packaging / f"{APP_ID}.png", appdir / ".DirIcon")
    install(packaging / f"{APP_ID}.png", usr / f"share/icons/hicolor/256x256/apps/{APP_ID}.png")


def check_symbol_versions(
    appdir: Path,
    max_glibc: str = DEFAULT_MAX_GLIBC,
    max_glibcxx: str = DEFAULT_MAX_GLIBCXX,
    max_cxxabi: str = DEFAULT_MAX_CXXABI,
) -> tuple[list[str], str, str, str]:
    """检查全部 ELF 所需符号版本上限，返回超限报错行及观察到的最高 GLIBC、GLIBCXX、CXXABI。"""
    usr = appdir / "usr"
    caps = {
        "GLIBC": (max_glibc, parse_version(max_glibc)),
        "GLIBCXX": (max_glibcxx, parse_version(max_glibcxx)),
        "CXXABI": (max_cxxabi, parse_version(max_cxxabi)),
    }
    seen: dict[str, set[str]] = {"GLIBC": set(), "GLIBCXX": set(), "CXXABI": set()}
    errors: list[str] = []
    for path in sorted(usr.rglob("*")):
        if not is_elf(path):
            continue
        rel = path.relative_to(appdir)
        over: dict[str, dict[str, str]] = {"GLIBC": {}, "GLIBCXX": {}, "CXXABI": {}}
        for line in run("objdump", "-T", path).splitlines():
            match = VERSIONED_SYMBOL_RE.search(line)
            if not match:
                continue
            family, ver, sym = match.groups()
            parsed = parse_version(ver)
            seen[family].add(ver)
            if parsed > caps[family][1]:
                bucket = over[family]
                if sym not in bucket or parse_version(bucket[sym]) < parsed:
                    bucket[sym] = ver
        for family in ("GLIBC", "GLIBCXX", "CXXABI"):
            bucket = over[family]
            if bucket:
                hi = max(bucket.values(), key=parse_version)
                details = ", ".join(f"{s}@{family}_{v}" for s, v in sorted(bucket.items()))
                errors.append(f"{rel}: requires {family}_{hi} > {family}_{caps[family][0]} ({details})")
    tops = tuple(
        f"{family}_{max(seen[family], key=parse_version)}" if seen[family] else "none"
        for family in ("GLIBC", "GLIBCXX", "CXXABI")
    )
    return errors, tops[0], tops[1], tops[2]


def verify(
    appdir: Path,
    max_glibc: str = DEFAULT_MAX_GLIBC,
    max_glibcxx: str = DEFAULT_MAX_GLIBCXX,
    max_cxxabi: str = DEFAULT_MAX_CXXABI,
) -> None:
    usr = appdir / "usr"
    errors = []
    # AppImage 顶层入口与图标规范：正好一个 .desktop、可执行 AppRun、真实 PNG .DirIcon 且与 Icon= 一致。
    apprun = appdir / "AppRun"
    if apprun.is_symlink() or not apprun.is_file():
        errors.append("AppRun is missing at AppDir root")
    elif not os.access(apprun, os.X_OK):
        errors.append("AppRun is not executable")

    desktops = sorted(p for p in appdir.iterdir() if p.name.endswith(".desktop") and not p.is_symlink() and p.is_file())
    icon_name = ""
    if len(desktops) != 1:
        errors.append(f"AppDir root must contain exactly one .desktop file, found {len(desktops)}")
    else:
        match = re.search(r"^Icon=(.+)$", desktops[0].read_text(encoding="utf-8"), re.MULTILINE)
        if not match or not match.group(1).strip():
            errors.append(f"{desktops[0].name}: missing Icon= entry")
        else:
            icon_name = match.group(1).strip()

    dir_icon = appdir / ".DirIcon"
    if dir_icon.is_symlink():
        errors.append(".DirIcon must be a regular file, not a symlink")
    elif not dir_icon.is_file():
        errors.append(".DirIcon is missing at AppDir root")
    else:
        dir_icon_bytes = dir_icon.read_bytes()
        if not dir_icon_bytes.startswith(PNG_SIGNATURE):
            errors.append(".DirIcon is not a PNG file")
        elif icon_name:
            named_icon = appdir / f"{icon_name}.png"
            if named_icon.is_symlink() or not named_icon.is_file():
                errors.append(f"icon referenced by .desktop is missing: {named_icon.name}")
            elif named_icon.read_bytes() != dir_icon_bytes:
                errors.append(f".DirIcon content differs from {named_icon.name}")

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
    # 校验包内不含非运行开发文件、头文件或编译中间文件（许可目录除外），自编二进制不含编译机路径。
    for path in usr.rglob("*"):
        if path.is_symlink() or not path.is_file():
            continue
        rel = path.relative_to(usr)
        if rel.parts[:4] == ("share", "doc", "rawlab", "licenses"):
            continue
        if path.suffix.lower() in FORBIDDEN_PACKAGE_SUFFIXES or any(
            path.match(pattern) for pattern in NON_RUNTIME_DATA_PATTERNS
        ):
            errors.append(f"usr/{rel}: non-runtime development file must not be packaged")
    for rel_elf in SELF_BUILT_ELFS:
        elf_path = usr / rel_elf
        if elf_path.is_file():
            data = elf_path.read_bytes()
            leaked = []
            for m in BUILD_PATH_RE.finditer(data):
                hit = m.group(0).decode("ascii", "ignore")
                # 排除 OpenCV 上游宏写入的 2 处构建配置常量（cv::getBuildInformation 与 utils::findDataFile），其余源码/工具链路径一律禁止。
                ctx = data[max(0, m.start() - 48):m.end() + 48]
                if hit.endswith("/_deps/rawlab_opencv_contrib-src/modules") or b"Location (extra):" in ctx:
                    continue
                if b"utils::findDataFile()" in ctx:
                    continue
                leaked.append(hit)
            leaked = sorted(set(leaked))
            if leaked:
                errors.append(f"usr/{rel_elf}: embeds build-machine path ({leaked[0]})")
    # These files are not in git, so a fresh checkout silently misses them.
    looks = usr / "Shared/BundledLooks"
    bad = [look["fileName"] for look in json.loads((looks / "catalog.json").read_text())
           if not (looks / look["fileName"]).exists()
           or hashlib.sha256((looks / look["fileName"]).read_bytes()).hexdigest() != look["sha256"]]
    recipes = list((usr / "RawLabMac/Resources/MasterRecipes").glob("*.cube"))
    if bad or len(recipes) < 14:
        errors.append(f"look files are missing or changed ({bad}, {len(recipes)} recipes); run scripts/assets/prepare.py")
    abi_errors, top_glibc, top_glibcxx, top_cxxabi = check_symbol_versions(
        appdir, max_glibc=max_glibc, max_glibcxx=max_glibcxx, max_cxxabi=max_cxxabi
    )
    errors += abi_errors
    if errors:
        sys.exit("\n".join(errors))
    print(f"AppDir ok, needs glibc {top_glibc}, libstdc++ {top_glibcxx}, cxxabi {top_cxxabi}")


def main() -> None:
    default_built = os.environ.get("RAWLAB_BUILT_DEPS_PREFIX") or ""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True, help="built rawlab binary")
    parser.add_argument("--core", type=Path, required=True, help="directory with libsony2fuji.so")
    parser.add_argument("--qt", type=Path, required=True, help="Qt prefix")
    parser.add_argument("--gphoto", type=Path, help="directory with libgphoto2.so.6 and its driver folders")
    parser.add_argument("--built-deps", type=Path, default=Path(default_built) if default_built else None,
                        help="prefix of libraries built from pinned upstream sources")
    parser.add_argument("--ai-runtime", type=Path, help="folder from fetch-ai-runtime.sh, for a core with AI denoise")
    parser.add_argument("--appdir", type=Path, required=True)
    parser.add_argument("--patchelf", default="patchelf", help="patchelf command line")
    parser.add_argument("--ci-trial-host-abi", action="store_true",
                        help="allow Ubuntu 24.04 CI host symbol versions for trial packaging only (do not release)")
    args = parser.parse_args()
    if args.ci_trial_host_abi:
        print(CI_TRIAL_NOTICE, file=sys.stderr, flush=True)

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
                if source.stem not in UNUSED_CAMERA_DRIVERS:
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
        shutil.copytree(
            ROOT / data,
            usr / data,
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns(*NON_RUNTIME_DATA_PATTERNS),
        )
    for data in DATA_FILES:
        install(ROOT / data, usr / data)
    for text in LICENSES:
        install(ROOT / text, usr / "share/doc/rawlab" / Path(text).name)

    install_appdir_metadata(args.appdir, ROOT / "RawLabLinux/Packaging")

    copy_libraries(usr, args.qt, args.core, args.built_deps)
    collect_licenses(usr, args.qt, args.core, args.built_deps)
    subprocess.run(["strip", "--strip-unneeded", usr / "bin/rawlab", usr / "bin/sony2fuji",
                    usr / "lib/libsony2fuji.so"], check=True)
    set_runpaths(usr, shlex.split(args.patchelf))
    if args.ci_trial_host_abi:
        verify(args.appdir, max_glibc=CI_TRIAL_MAX_GLIBC, max_glibcxx=CI_TRIAL_MAX_GLIBCXX,
               max_cxxabi=CI_TRIAL_MAX_CXXABI)
    else:
        verify(args.appdir)


if __name__ == "__main__":
    main()
