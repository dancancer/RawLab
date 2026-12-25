"""A local Linux runner gets its packages from the provisioning script, the hosted container from ci-build-smoke.sh."""

from __future__ import annotations

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[3]


def apt_packages(script: str) -> set[str]:
    """The packages after --no-install-recommends, up to the end of that command."""
    text = (ROOT / script).read_text(encoding="utf-8")
    [command] = re.findall(r"apt-get install [^\n]*--no-install-recommends((?:[^\n]*\\\n)*[^\n]*)", text)
    return {word for word in command.split(">")[0].split() if word != "\\"}


class RunnerPackagesTests(unittest.TestCase):
    def test_provisioning_installs_what_the_linux_job_needs(self) -> None:
        needed = apt_packages("RawLabLinux/scripts/ci-build-smoke.sh")
        provisioned = apt_packages("scripts/ci/jit/install-linux-owner.sh")
        self.assertIn("squashfs-tools", needed)
        # Ubuntu Server already has dbus-daemon; only the container lacks it.
        self.assertEqual(needed - provisioned, {"dbus-daemon"})


if __name__ == "__main__":
    unittest.main()
