"""Revert-to-red tests for the five RawLabLinux C++17 generated headers."""

from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]

GENERATORS: tuple[tuple[str, str], ...] = (
    ("scripts/specs/generate.py", "RawLabLinux/Generated/AdjustmentFieldSpec.g.h"),
    ("scripts/specs/generate_agent_policy.py", "RawLabLinux/Generated/AgentPolicy.g.h"),
    ("scripts/localization/generate.py", "RawLabLinux/Generated/Strings.g.h"),
    ("scripts/catalog/generate.py", "RawLabLinux/Generated/Catalog.g.h"),
    ("scripts/version/generate.py", "RawLabLinux/Generated/Version.g.h"),
)


def _copy_rel(dst_root: Path, rel_paths: tuple[str, ...] | list[str]) -> None:
    for rel in rel_paths:
        src = ROOT / rel
        dst = dst_root / rel
        if src.is_dir():
            shutil.copytree(src, dst, dirs_exist_ok=True)
        else:
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)


def _run_check(generator_rel: str, root: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(ROOT / generator_rel), "--check", "--root", str(root)],
        capture_output=True,
        text=True,
        cwd=ROOT,
    )


class RawLabLinuxCodegenHeadersTests(unittest.TestCase):
    def test_all_five_generators_check_pass_on_repo(self) -> None:
        for gen_rel, header_rel in GENERATORS:
            with self.subTest(generator=gen_rel, header=header_rel):
                self.assertTrue((ROOT / header_rel).is_file(), f"Missing generated header: {header_rel}")
                res = _run_check(gen_rel, ROOT)
                self.assertEqual(res.returncode, 0, f"{gen_rel} --check failed:\n{res.stdout}\n{res.stderr}")

    def _assert_mutate_and_delete_fail_check(
        self,
        gen_rel: str,
        header_rel: str,
        required_files: tuple[str, ...] | list[str],
    ) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-linux-codegen-") as tmp:
            tmp_root = Path(tmp)
            _copy_rel(tmp_root, required_files)

            baseline = _run_check(gen_rel, tmp_root)
            self.assertEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)

            target = tmp_root / header_rel
            original = target.read_bytes()
            mutated_bytes = original + b"// drift\n"
            target.write_bytes(mutated_bytes)

            mutated_res = _run_check(gen_rel, tmp_root)
            self.assertNotEqual(mutated_res.returncode, 0, f"Mutating {header_rel} must fail {gen_rel} --check")
            self.assertIn(header_rel, mutated_res.stderr)
            self.assertEqual(target.read_bytes(), mutated_bytes, "--check must not overwrite mutated header")

            target.unlink()
            deleted_res = _run_check(gen_rel, tmp_root)
            self.assertNotEqual(deleted_res.returncode, 0, f"Deleting {header_rel} must fail {gen_rel} --check")
            self.assertIn(header_rel, deleted_res.stderr)
            self.assertFalse(target.exists(), "--check must not recreate missing header")

    def test_adjustment_field_spec_header_revert_to_red(self) -> None:
        self._assert_mutate_and_delete_fail_check(
            "scripts/specs/generate.py",
            "RawLabLinux/Generated/AdjustmentFieldSpec.g.h",
            (
                "Shared/specs/adjustment-fields-v1.json",
                "Shared/RawLabKit/AdjustmentFieldSpec.generated.swift",
                "RawLabAndroid/app/src/main/java/com/rawlab/android/adjustments/AdjustmentFieldSpec.kt",
                "RawLabWindows/Core/AdjustmentFieldSpec.g.cs",
                "RawLabLinux/Generated/AdjustmentFieldSpec.g.h",
            ),
        )

    def test_agent_policy_header_revert_to_red(self) -> None:
        self._assert_mutate_and_delete_fail_check(
            "scripts/specs/generate_agent_policy.py",
            "RawLabLinux/Generated/AgentPolicy.g.h",
            (
                "Shared/specs/agent-policy-v1.json",
                "lutools/src/domain/recipe/agent_policy.generated.h",
                "Shared/RawLabKit/AgentPolicy.generated.swift",
                "RawLabWindows/Core/AgentPolicy.g.cs",
                "tools/mcp/src/rawlab_mcp/agent_policy.json",
                "RawLabLinux/Generated/AgentPolicy.g.h",
            ),
        )

    def test_localization_strings_header_revert_to_red(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-linux-l10n-") as tmp:
            tmp_root = Path(tmp)
            _copy_rel(tmp_root, ("Shared/strings",))
            gen_res = subprocess.run(
                [sys.executable, str(ROOT / "scripts/localization/generate.py"), "--root", str(tmp_root)],
                capture_output=True,
                text=True,
                cwd=ROOT,
            )
            self.assertEqual(gen_res.returncode, 0, gen_res.stdout + gen_res.stderr)
            self.assertEqual(_run_check("scripts/localization/generate.py", tmp_root).returncode, 0)

            header_rel = "RawLabLinux/Generated/Strings.g.h"
            target = tmp_root / header_rel
            original = target.read_bytes()
            mutated_bytes = original + b"// drift\n"
            target.write_bytes(mutated_bytes)

            mutated_res = _run_check("scripts/localization/generate.py", tmp_root)
            self.assertNotEqual(mutated_res.returncode, 0)
            self.assertIn(header_rel, mutated_res.stderr)
            self.assertEqual(target.read_bytes(), mutated_bytes)

            target.unlink()
            deleted_res = _run_check("scripts/localization/generate.py", tmp_root)
            self.assertNotEqual(deleted_res.returncode, 0)
            self.assertIn(header_rel, deleted_res.stderr)
            self.assertFalse(target.exists())

            target.write_bytes(original)
            rogue = tmp_root / "RawLabLinux/Generated/StringsExtra.h"
            rogue.write_text("// unowned\n", encoding="utf-8")
            rogue_res = _run_check("scripts/localization/generate.py", tmp_root)
            self.assertNotEqual(rogue_res.returncode, 0)
            self.assertIn("Unowned catalog", rogue_res.stderr)

    def test_catalog_header_revert_to_red(self) -> None:
        self._assert_mutate_and_delete_fail_check(
            "scripts/catalog/generate.py",
            "RawLabLinux/Generated/Catalog.g.h",
            (
                "Shared/master-recipes.json",
                "Shared/BundledLooks/catalog.json",
                "Shared/BundledLooks/HDR",
                "Shared/assets-manifest.json",
                "tools/mcp/src/rawlab_mcp/catalog_data.json",
                "RawLabLinux/Generated/Catalog.g.h",
            ),
        )

    def test_version_header_revert_to_red(self) -> None:
        self._assert_mutate_and_delete_fail_check(
            "scripts/version/generate.py",
            "RawLabLinux/Generated/Version.g.h",
            (
                "Shared/version.json",
                "RawLab/RawLab/Resources/Info.plist",
                "RawLabMac/Info.plist",
                "RawLabAndroid/app/build.gradle.kts",
                "RawLabWindows/RawLabWindows.csproj",
                "RawLabLinux/Generated/Version.g.h",
            ),
        )

    def test_mutating_adjustment_spec_reports_linux_header_stale(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-linux-spec-drift-") as tmp:
            tmp_root = Path(tmp)
            _copy_rel(
                tmp_root,
                (
                    "Shared/specs/adjustment-fields-v1.json",
                    "Shared/RawLabKit/AdjustmentFieldSpec.generated.swift",
                    "RawLabAndroid/app/src/main/java/com/rawlab/android/adjustments/AdjustmentFieldSpec.kt",
                    "RawLabWindows/Core/AdjustmentFieldSpec.g.cs",
                    "RawLabLinux/Generated/AdjustmentFieldSpec.g.h",
                ),
            )
            self.assertEqual(_run_check("scripts/specs/generate.py", tmp_root).returncode, 0)

            spec_copy = tmp_root / "Shared/specs/adjustment-fields-v1.json"
            doc = json.loads(spec_copy.read_text(encoding="utf-8"))
            next(f for f in doc["fields"] if f["field_id"] == "light.exposure")["protocol"]["max"] = 15.0
            spec_copy.write_text(json.dumps(doc), encoding="utf-8")

            res = _run_check("scripts/specs/generate.py", tmp_root)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("RawLabLinux/Generated/AdjustmentFieldSpec.g.h", res.stderr)


if __name__ == "__main__":
    unittest.main()
