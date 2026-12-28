"""CI does not package the app for changes outside RawLabLinux and lutools, so check here that its files still exist."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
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


if __name__ == "__main__":
    unittest.main()
