"""Execute the Windows job's environment setup without installing tools or touching E:."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import yaml


ROOT = Path(__file__).resolve().parents[2]
PWSH = os.environ.get("RAWLAB_TEST_PWSH") or shutil.which("pwsh")


@unittest.skipUnless(PWSH, "PowerShell is needed to execute the Windows job setup")
class WindowsJobEnvironmentTests(unittest.TestCase):
    def configure(self, environment, directory, job_name="windows", **runner_env):
        workflow = yaml.load((ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        steps = workflow["jobs"][job_name]["steps"]
        configure = [step for step in steps if step.get("id") == "windows-env"]
        self.assertEqual(len(configure), 1, f"Configure both Windows runner types before installing tools ({job_name})")
        output = directory / "github-env"
        output.write_text("EXISTING=kept\n", encoding="utf-8")
        # Only what the test passes: a local runner's .env sets these, the test machine must not.
        inherited = {key: value for key, value in os.environ.items() if not key.startswith("RAWLAB_CI_")}
        result = subprocess.run(
            [PWSH, "-NoProfile", "-NonInteractive", "-Command", configure[0]["run"]],
            env={**inherited, "CI_RUNNER_ENVIRONMENT": environment,
                 "RUNNER_TEMP": str(directory), "GITHUB_ENV": str(output), **runner_env},
            capture_output=True, text=True, encoding="utf-8", errors="replace")
        values = dict(line.split("=", 1) for line in output.read_text(encoding="utf-8").splitlines())
        return result, values

    def test_hosted_jobs_keep_paths_under_runner_temp_and_cap_build_processes(self):
        for job_name in ("windows", "windows-batch-selection"):
            with self.subTest(job=job_name), tempfile.TemporaryDirectory(prefix="rawlab windows ") as directory:
                result, values = self.configure("github-hosted", Path(directory), job_name=job_name)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(values, {
                    "EXISTING": "kept", "DOTNET_INSTALL_DIR": directory + "\\rawlab-ci\\dotnet",
                    "RAWLAB_LENS_SOURCE_CACHE": directory + "\\rawlab-ci\\cache\\lens-sources",
                    "RAWLAB_AI_SHARED_CACHE": directory + "\\rawlab-ci\\cache",
                    "RAWLAB_SOURCE_ARCHIVE_CACHE": directory + "\\rawlab-ci\\cache\\rawlab-deps",
                    "RAWLAB_HDR_SOURCE_CACHE": directory + "\\rawlab-ci\\cache",
                    "PIP_CACHE_DIR": directory + "\\rawlab-ci\\cache\\pip",
                    "RAWLAB_CI_LIBCLANG_DIR": directory + "\\rawlab-ci\\tools\\libclang-18.1.1",
                    "JOBS": "4", "CMAKE_BUILD_PARALLEL_LEVEL": "4", "CL_MPCount": "4",
                })

    def test_local_jobs_keep_paths_under_the_runner_ci_root_and_its_job_count(self):
        for job_name in ("windows", "windows-batch-selection"):
            with self.subTest(job=job_name), tempfile.TemporaryDirectory(prefix="rawlab windows ") as directory:
                ci_root = Path(directory) / "ci root"
                ci_root.mkdir()
                result, values = self.configure("self-hosted", Path(directory), job_name=job_name,
                                                RAWLAB_CI_ROOT=str(ci_root), RAWLAB_CI_JOBS="6")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                root = str(ci_root)
                self.assertEqual(values, {
                    "EXISTING": "kept", "DOTNET_INSTALL_DIR": root + "\\dotnet",
                    "RAWLAB_LENS_SOURCE_CACHE": root + "\\cache\\lens-sources",
                    "RAWLAB_AI_SHARED_CACHE": root + "\\cache",
                    "RAWLAB_SOURCE_ARCHIVE_CACHE": root + "\\cache\\rawlab-deps",
                    "RAWLAB_HDR_SOURCE_CACHE": root + "\\cache",
                    "PIP_CACHE_DIR": root + "\\cache\\pip",
                    "RAWLAB_CI_LIBCLANG_DIR": root + "\\tools\\libclang-18.1.1",
                    "RAWLAB_ASSET_CACHE": root + "\\cache\\assets",
                    "JOBS": "6", "CMAKE_BUILD_PARALLEL_LEVEL": "6", "CL_MPCount": "6",
                })

    def test_local_runner_without_a_ci_root_is_rejected_without_changing_the_job(self):
        for job_name in ("windows", "windows-batch-selection"):
            with tempfile.TemporaryDirectory() as directory:
                for runner_env in ({}, {"RAWLAB_CI_ROOT": str(Path(directory) / "missing")}):
                    with self.subTest(job=job_name, **runner_env):
                        result, values = self.configure("self-hosted", Path(directory), job_name=job_name, **runner_env)
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("Local Windows runners set RAWLAB_CI_ROOT in the runner .env.", result.stderr)
                        self.assertEqual(values, {"EXISTING": "kept"})

    def test_unknown_runner_environment_fails_without_changing_the_job(self):
        for job_name in ("windows", "windows-batch-selection"):
            with self.subTest(job=job_name), tempfile.TemporaryDirectory() as directory:
                result, values = self.configure("unknown", Path(directory), job_name=job_name)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Unknown Windows runner environment.", result.stderr)
                self.assertEqual(values, {"EXISTING": "kept"})


if __name__ == "__main__":
    unittest.main()
