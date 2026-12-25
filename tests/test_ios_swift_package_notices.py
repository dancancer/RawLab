"""The iOS app must carry the licences of the Swift packages that are linked into it, in the versions that it uses."""
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT / "RawLab/RawLab.xcodeproj"
# Xcode resolves these for swift-crypto and swift-nio, but none of their code is in the app.
NOT_LINKED = {"swift-asn1", "swift-system"}


class SwiftPackageNoticeTests(unittest.TestCase):
    def setUp(self):
        self.notice = (ROOT / "lutools/platform/ios/ThirdPartyNotices.md").read_text(encoding="utf-8")

    def test_every_linked_package_is_named_with_its_version(self):
        resolved = PROJECT / "project.xcworkspace/xcshareddata/swiftpm/Package.resolved"
        used = {f"{pin['identity']} {pin['state']['version']}" for pin in json.loads(resolved.read_text())["pins"]
                if pin["identity"] not in NOT_LINKED}
        named = set(re.findall(r"\bswift-[a-z-]+ \d[\d.]*\d", self.notice))
        self.assertEqual(named, used, "update the notice, and compare the licence files with the new versions")

    def test_the_named_licence_files_are_in_the_app(self):
        folder = "RawLab/Resources/Licenses"
        named = set(re.findall(r"`Licenses/([^`/]+\.txt)` in the app|`Licenses/(swift-[^`/]+)`", self.notice))
        self.assertEqual({first or second for first, second in named},
                         {path.name for path in (ROOT / "RawLab" / folder).iterdir()})
        self.assertIn(f"path = {folder};", (PROJECT / "project.pbxproj").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
