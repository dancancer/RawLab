"""CI does not package the app for changes outside RawLabLinux and lutools, so check here that its files still exist."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "Packaging"))
import make_appdir  # noqa: E402


class PackagedFilesTests(unittest.TestCase):
    def test_every_packaged_path_is_in_git_or_in_the_asset_manifest(self) -> None:
        root = make_appdir.ROOT
        files = subprocess.run(["git", "ls-files"], cwd=root, check=True, text=True,
                               stdout=subprocess.PIPE).stdout.splitlines()
        manifest = json.loads((root / "Shared/assets-manifest.json").read_text())
        files += [file["path"] for group in manifest["groups"].values() for file in group["files"]]
        packaged = [*make_appdir.LICENSES, *make_appdir.CORE_LICENSES, *make_appdir.DATA_DIRS, *make_appdir.DATA_FILES]
        known = set(files) | {str(folder) for file in files for folder in Path(file).parents}
        self.assertEqual([path for path in packaged if path not in known], [])

    def test_non_runtime_data_ignore_excludes_dev_metadata_and_keeps_licenses(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src"
            dst = Path(tmp) / "dst"
            for rel in (
                "generated-set-a.md",
                "generated-look-color.json",
                "prompts.json",
                "pack_manifest.json",
                "diffusion_manifest.json",
                "NOTICE.md",
                "film_pack_v4.rfilm",
                "look.cube",
                "icon.png",
            ):
                p = src / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text("ok", encoding="utf-8")
            shutil.copytree(src, dst, ignore=shutil.ignore_patterns(*make_appdir.NON_RUNTIME_DATA_PATTERNS))
            remaining = {p.name for p in dst.iterdir()}
            self.assertEqual(remaining, {"NOTICE.md", "film_pack_v4.rfilm", "look.cube", "icon.png"})

    def _make_minimal_appdir(self, root: Path) -> Path:
        appdir = root / "AppDir"
        usr = appdir / "usr"
        looks = usr / "Shared/BundledLooks"
        looks.mkdir(parents=True)
        look_bytes = b"LUT_3D_SIZE 2\n"
        (looks / "test.cube").write_bytes(look_bytes)
        (looks / "catalog.json").write_text(json.dumps([
            {"fileName": "test.cube", "sha256": hashlib.sha256(look_bytes).hexdigest()}
        ]), encoding="utf-8")
        recipes = usr / "RawLabMac/Resources/MasterRecipes"
        recipes.mkdir(parents=True)
        for idx in range(14):
            (recipes / f"r{idx}.cube").write_text("cube", encoding="utf-8")
        (usr / "bin").mkdir(parents=True)
        (usr / "bin/sony2fuji").write_bytes(b"clean /rawlab/lutools/src/cli/main.cpp")
        (usr / "lib").mkdir(parents=True)
        # 第三方预编译库里的路径不应误报
        (usr / "lib/libQt6Quick.so.6").write_bytes(b"/" + b"home/qt/work/qt/qquickdesignersupport.cpp")
        # 许可证目录里的文件不应误报
        lic = usr / "share/doc/rawlab/licenses/core"
        lic.mkdir(parents=True)
        (lic / "example.h").write_text("license text", encoding="utf-8")
        make_appdir.install_appdir_metadata(appdir, make_appdir.ROOT / "RawLabLinux/Packaging")
        return appdir

    def test_verify_rejects_non_runtime_files_and_build_paths_in_self_built_binaries(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            appdir = self._make_minimal_appdir(Path(tmp))
            usr = appdir / "usr"

            # 非运行开发文件必须被拒绝
            leaked_dev = usr / "RawLabMac/Resources/FilmIcons/generated-set-a.md"
            leaked_dev.parent.mkdir(parents=True, exist_ok=True)
            leaked_dev.write_text("prompt", encoding="utf-8")
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("non-runtime development file", str(ctx.exception))
            leaked_dev.unlink()

            # 头文件必须被拒绝
            leaked_hdr = usr / "include/foo.h"
            leaked_hdr.parent.mkdir(parents=True, exist_ok=True)
            leaked_hdr.write_text("// header", encoding="utf-8")
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("non-runtime development file", str(ctx.exception))
            leaked_hdr.unlink()

            # 自编二进制里残留编译机路径必须被拒绝
            (usr / "bin/sony2fuji").write_bytes(b"/" + b"home/builder/rawlab/lutools/src/cli/main.cpp")
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("embeds build-machine path", str(ctx.exception))

    def test_diricon_desktop_and_apprun_metadata_and_checks(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            appdir = self._make_minimal_appdir(Path(tmp))
            dir_icon = appdir / ".DirIcon"
            named_icon = appdir / f"{make_appdir.APP_ID}.png"
            self.assertTrue(dir_icon.is_file())
            self.assertFalse(dir_icon.is_symlink(), ".DirIcon must be a real file, not a symlink")
            self.assertEqual(dir_icon.read_bytes(), named_icon.read_bytes())
            self.assertTrue(dir_icon.read_bytes().startswith(make_appdir.PNG_SIGNATURE))

            # 缺 .DirIcon 变红
            orig_icon = dir_icon.read_bytes()
            dir_icon.unlink()
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn(".DirIcon is missing", str(ctx.exception))

            # .DirIcon 为符号链接变红
            dir_icon.symlink_to(named_icon.name)
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("not a symlink", str(ctx.exception))
            dir_icon.unlink()

            # .DirIcon 不是 PNG 变红
            dir_icon.write_bytes(b"not a png")
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("not a PNG", str(ctx.exception))

            # .DirIcon 内容与 Icon= 图标不一致变红
            dir_icon.write_bytes(make_appdir.PNG_SIGNATURE + b"different")
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("differs from", str(ctx.exception))
            dir_icon.write_bytes(orig_icon)

            # 顶层多个 .desktop 变红
            extra_desktop = appdir / "extra.desktop"
            extra_desktop.write_text("[Desktop Entry]\nName=Extra\n", encoding="utf-8")
            with self.assertRaises(SystemExit) as ctx:
                make_appdir.verify(appdir)
            self.assertIn("exactly one .desktop", str(ctx.exception))
            extra_desktop.unlink()

            # AppRun 不可执行变红
            apprun = appdir / "AppRun"
            orig_mode = apprun.stat().st_mode
            apprun.chmod(0o644)
            try:
                with self.assertRaises(SystemExit) as ctx:
                    make_appdir.verify(appdir)
                self.assertIn("AppRun is not executable", str(ctx.exception))
            finally:
                apprun.chmod(orig_mode)

    def test_build_appimage_enforces_cli_version_against_shared_version_json(self) -> None:
        script = (make_appdir.ROOT / "RawLabLinux/Packaging/build-appimage.sh").read_text(encoding="utf-8")
        self.assertIn('EXPECTED_CLI_VERSION="RawLab $VERSION (build $BUILD_NUMBER)"', script)
        self.assertIn('if [[ "$cli_version" != "$EXPECTED_CLI_VERSION" ]]; then', script)


if __name__ == "__main__":
    unittest.main()
