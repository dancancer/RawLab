from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
GATE = ROOT / "RawLabMac/tests/ax-gate.sh"

AX_SUITES = (
    "RawLabMac/tests/hdr/hdr-rendition-ui.sh",
    "RawLabMac/tests/ui/color-grading-input-ui.sh",
    "RawLabMac/tests/ui/system-menu-language.sh",
)

FAIL_REASON = ("RAWLAB_REQUIRE_AX is set but accessibility is not granted; "
               "the AX checks cannot run")

SKIP_NOTICE = "SKIP: accessibility is not trusted here; the AX checks did not run"


class AxGateTests(unittest.TestCase):
    def test_shared_gate_defines_require_ax_fail_and_skip(self):
        text = GATE.read_text(encoding="utf-8")
        self.assertIn("rawlab_ax_gate()", text)
        self.assertIn('RAWLAB_REQUIRE_AX:-', text)
        self.assertIn(FAIL_REASON, text)
        self.assertIn("SKIP:", text)

    def test_each_ax_suite_sources_and_calls_the_shared_gate(self):
        for rel in AX_SUITES:
            with self.subTest(suite=rel):
                text = (ROOT / rel).read_text(encoding="utf-8")
                self.assertIn("RawLabMac/tests/ax-gate.sh", text,
                              f"{rel} must source the shared AX gate")
                self.assertIn("\nrawlab_ax_gate\n", text,
                              f"{rel} must call rawlab_ax_gate, which exits on its own")

    def test_rendition_guard_keeps_the_shared_fail_reason_wording(self):
        swift = (ROOT / "RawLabMac/tests/hdr/HDRRenditionUITests.swift").read_text(encoding="utf-8")
        self.assertIn(FAIL_REASON, swift,
                      "the second-layer Swift guard must keep the gate's one-line reason")

    def test_ios_mixed_suite_runs_models_unconditionally_with_the_gate_as_second_layer(self):
        shell = (ROOT / "RawLab/tests/ios-reset-entry-ui.sh").read_text(encoding="utf-8")
        self.assertNotIn("rawlab_ax_gate", shell,
                         "the mixed suite must compile and run its model checks unconditionally")
        swift = (ROOT / "RawLab/tests/ui/IOSResetEntryUITests.swift").read_text(encoding="utf-8")
        self.assertIn("AXIsProcessTrusted()", swift,
                      "the guard must read the same in-process API the gate probes")
        self.assertIn('environment["RAWLAB_REQUIRE_AX"]', swift,
                      "the FAIL state must key on RAWLAB_REQUIRE_AX")
        self.assertIn(FAIL_REASON, swift,
                      "the iOS second-layer guard must keep the gate's one-line reason")
        self.assertIn(f'"{SKIP_NOTICE}"', swift,
                      "the iOS honest-skip line must match the gate and the models allow-list")
        self.assertIn('"::warning::" + notice', swift,
                      "the skip must keep the ::warning:: twin apple-models.sh matches on")
        last_model = max(swift.rindex('print("PASS: '), swift.rindex("try check("))
        self.assertLess(last_model, swift.index(FAIL_REASON),
                        "the gate FAIL must not outrun the model assertions; it would mask real failures")
        self.assertLess(last_model, swift.index(SKIP_NOTICE),
                        "the model assertions must run before the trailing AX skip is logged")


if __name__ == "__main__":
    unittest.main()
