"""Pure-Python E2E contract tests (Ubuntu `contracts` CI safe, zero native binaries required)."""

from __future__ import annotations

import ast
from collections import Counter
import importlib
import inspect
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import unittest
from unittest import mock
import warnings

import pytest

from tests.e2e_perf.catalog import (
    ALL_CASES,
    CASE_BY_ID,
    FEATURES,
    PARITY_ALWAYS,
    POST_OPT_STRICT,
    TIER1_CASES,
    TIER2_CASES,
    TIER3_CASES,
    TIER4_CASES,
    VALID_CHANNELS,
    VALID_PHASE_POLICIES,
)
import tests.e2e_perf.config as config_mod
from tests.e2e_perf.config import canonical_mac_path, resolve_build_repo_root, resolve_config
from tests.e2e_perf.drivers.client_runners import F02_ANDROID_UNIT_TEST_FILTERS, _count_android_unit_tests
from tests.e2e_perf.phase import PHASE_BASELINE, PHASE_POST_OPT, PhaseController, TelemetryStore
from tests.e2e_perf.reporters import build_report_payload, render_markdown_report

REPO_ROOT = Path(__file__).resolve().parents[2]
E2E_ROOT = Path(__file__).resolve().parent

_UNIX_USERS = "/" + "[Uu]sers"
_UNIX_HOME = "/" + "home"
_WIN_USERS = r"[A-Za-z]:[/\\]{1,2}[Uu]" + r"sers[/\\]{1,2}"
_WORKSTATION_PATH_RE = re.compile(
    rf"(?<![A-Za-z0-9._-])(?:{_UNIX_USERS}|{_UNIX_HOME})/[A-Za-z0-9._-]+"
    rf"|{_WIN_USERS}[A-Za-z0-9._-]+"
)
_CASE_FN_RE = re.compile(r"^test_t[1-4]_(?:f\d{2}_)?\d{2}\b")


class E2EContractsTests(unittest.TestCase):
    def test_catalog_completeness_and_schema(self) -> None:
        self.assertGreaterEqual(len(TIER1_CASES), 100)
        self.assertGreaterEqual(len(TIER2_CASES), 100)
        self.assertGreaterEqual(len(TIER3_CASES), 20)
        self.assertGreaterEqual(len(TIER4_CASES), 10)
        self.assertEqual(len(CASE_BY_ID), len(ALL_CASES), "Duplicate test ID in catalog.py")

        t1_counts = Counter(c.feature for c in TIER1_CASES)
        t2_counts = Counter(c.feature for c in TIER2_CASES)
        for feat in FEATURES:
            self.assertGreaterEqual(t1_counts[feat], 5, f"{feat} has <5 Tier 1 cases")
            self.assertGreaterEqual(t2_counts[feat], 5, f"{feat} has <5 Tier 2 cases")

        for spec in ALL_CASES:
            self.assertIn(spec.feature, FEATURES, spec.id)
            self.assertIn(spec.phase_policy, VALID_PHASE_POLICIES, spec.id)
            self.assertTrue(spec.channels, spec.id)
            for ch in spec.channels:
                self.assertIn(ch, VALID_CHANNELS, spec.id)
            if spec.tier in (1, 2):
                prefix = f"T{spec.tier}-{spec.feature}-"
                self.assertTrue(spec.id.startswith(prefix), f"Bad case ID {spec.id}")
            elif spec.tier == 3:
                self.assertRegex(spec.id, r"^T3-\d{2}$")
            elif spec.tier == 4:
                self.assertRegex(spec.id, r"^T4-\d{2}$")

    def test_existing_suites_importable_and_naming_valid(self) -> None:
        suites_dir = E2E_ROOT / "suites"
        self.assertTrue((suites_dir / "__init__.py").is_file())
        self.assertTrue((suites_dir / "conftest.py").is_file())

        with warnings.catch_warnings():
            warnings.simplefilter("ignore", pytest.PytestUnknownMarkWarning)
            for suite_path in sorted(suites_dir.glob("suite_*.py")):
                mod_name = f"tests.e2e_perf.suites.{suite_path.stem}"
                mod = importlib.import_module(mod_name)
                for name, obj in inspect.getmembers(mod, inspect.isfunction):
                    if name.startswith("test_"):
                        self.assertRegex(
                            name,
                            _CASE_FN_RE,
                            f"{suite_path.name}:{name} must follow test_t1_fXX_YY / test_t2_fXX_YY / test_t3_YY / test_t4_YY",
                        )
                        self.assertTrue(callable(obj))

    def test_all_tiers_catalog_suite_bijection(self) -> None:
        suites_dir = E2E_ROOT / "suites"
        expected_by_fn: dict[str, tuple[str, int, str, str, str, str | None]] = {}
        for spec in ALL_CASES:
            fn_name = f"test_{spec.id.lower().replace('-', '_')}"
            expected_by_fn[fn_name] = (
                spec.id,
                spec.tier,
                spec.feature,
                spec.suite_file,
                spec.phase_policy,
                spec.hw_device,
            )

        found_fns: dict[str, str] = {}
        for suite_path in sorted(suites_dir.glob("suite_*.py")):
            tree = ast.parse(suite_path.read_text(encoding="utf-8"), filename=str(suite_path))
            for node in tree.body:
                if not isinstance(node, ast.FunctionDef) or not node.name.startswith("test_"):
                    continue
                self.assertNotIn(node.name, found_fns, f"Duplicate function {node.name} in {suite_path.name}")
                found_fns[node.name] = suite_path.name
                self.assertIn(node.name, expected_by_fn, f"Extra suite function {suite_path.name}:{node.name} missing from catalog.py")

                spec_id, expected_tier, expected_feature, expected_file, expected_policy, expected_hw = expected_by_fn[node.name]
                self.assertEqual(suite_path.name, expected_file, f"{spec_id} defined in {suite_path.name}, expected {expected_file}")

                marks: set[str] = set()
                feature_marks: set[str] = set()
                hw_marks: set[str] = set()
                for dec in node.decorator_list:
                    if isinstance(dec, ast.Attribute) and isinstance(dec.value, ast.Attribute):
                        if isinstance(dec.value.value, ast.Name) and dec.value.value.id == "pytest" and dec.value.attr == "mark":
                            marks.add(dec.attr)
                    elif isinstance(dec, ast.Call) and isinstance(dec.func, ast.Attribute) and isinstance(dec.func.value, ast.Attribute):
                        if isinstance(dec.func.value.value, ast.Name) and dec.func.value.value.id == "pytest" and dec.func.value.attr == "mark":
                            marks.add(dec.func.attr)
                            if dec.func.attr == "feature" and dec.args and isinstance(dec.args[0], ast.Constant) and isinstance(dec.args[0].value, str):
                                feature_marks.add(dec.args[0].value)
                            elif dec.func.attr == "hw_device" and dec.args and isinstance(dec.args[0], ast.Constant) and isinstance(dec.args[0].value, str):
                                hw_marks.add(dec.args[0].value)

                self.assertIn(f"tier{expected_tier}", marks, f"{spec_id} missing @pytest.mark.tier{expected_tier}")
                self.assertIn(expected_feature, feature_marks, f"{spec_id} missing @pytest.mark.feature({expected_feature!r})")

                if expected_policy == PARITY_ALWAYS:
                    self.assertIn("parity_always", marks, f"{spec_id} missing @pytest.mark.parity_always")
                    self.assertNotIn("post_opt_strict", marks, f"{spec_id} must not have @pytest.mark.post_opt_strict")
                elif expected_policy == POST_OPT_STRICT:
                    self.assertIn("post_opt_strict", marks, f"{spec_id} missing @pytest.mark.post_opt_strict")
                    self.assertNotIn("parity_always", marks, f"{spec_id} must not have @pytest.mark.parity_always")
                    gate_ids: list[str] = []
                    for sub in ast.walk(node):
                        if isinstance(sub, ast.Call) and isinstance(sub.func, ast.Attribute) and sub.func.attr == "strict_gate":
                            if sub.args and isinstance(sub.args[0], ast.Constant) and isinstance(sub.args[0].value, str):
                                gate_ids.append(sub.args[0].value)
                    self.assertIn(spec_id, gate_ids, f"{spec_id} POST_OPT_STRICT function missing strict_gate({spec_id!r}, ...)")

                if expected_hw is not None:
                    self.assertIn(expected_hw, hw_marks, f"{spec_id} missing @pytest.mark.hw_device({expected_hw!r})")
                    hw_gate_pairs: list[tuple[str, str]] = []
                    for sub in ast.walk(node):
                        if isinstance(sub, ast.Call) and isinstance(sub.func, ast.Attribute) and sub.func.attr == "require_hw":
                            if (
                                len(sub.args) >= 2
                                and isinstance(sub.args[0], ast.Constant)
                                and isinstance(sub.args[0].value, str)
                                and isinstance(sub.args[1], ast.Constant)
                                and isinstance(sub.args[1].value, str)
                            ):
                                hw_gate_pairs.append((sub.args[0].value, sub.args[1].value))
                    self.assertIn((spec_id, expected_hw), hw_gate_pairs, f"{spec_id} missing require_hw({spec_id!r}, {expected_hw!r}, ...)")

        missing = sorted(set(expected_by_fn) - set(found_fns))
        self.assertEqual(missing, [], f"Catalog cases missing from suite_*.py: {missing}")
        self.assertEqual(len(found_fns), 236, f"Expected 236 E2E suite cases across Tiers 1-4, found {len(found_fns)}")

    def test_no_workstation_paths_in_e2e_perf(self) -> None:
        violations: list[str] = []
        for path in sorted(E2E_ROOT.rglob("*")):
            if not path.is_file():
                continue
            if "__pycache__" in path.parts or ".pytest_cache" in path.parts:
                continue
            if path.suffix.lower() not in {".py", ".cpp", ".h", ".swift", ".sh", ".md", ".ini", ".json"}:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(text.splitlines(), start=1):
                m = _WORKSTATION_PATH_RE.search(line)
                if m:
                    rel = path.relative_to(REPO_ROOT).as_posix()
                    violations.append(f"{rel}:{lineno}: {m.group(0)}")
        self.assertEqual(violations, [], "Workstation path(s) found:\n" + "\n".join(violations))

    def test_adjustment_fields_spec_structural_invariants(self) -> None:
        spec_path = REPO_ROOT / "Shared/specs/adjustment-fields-v1.json"
        self.assertTrue(spec_path.is_file(), f"Missing {spec_path}")
        doc = json.loads(spec_path.read_text(encoding="utf-8"))

        self.assertEqual(doc["spec_version"], 1)
        policy = doc["divergence_policy"]
        summary = doc["summary"]
        fields = doc["fields"]

        self.assertEqual(summary["total_fields"], 120)
        self.assertEqual(summary["transfer_fields"], 117)
        self.assertEqual(summary["local_only_fields"], 3)
        self.assertEqual(len(fields), summary["total_fields"])
        self.assertEqual(policy["max_divergent_fields"], 60)
        self.assertTrue(policy["monotonic_non_increasing"])
        self.assertLessEqual(summary["divergent_fields"], policy["max_divergent_fields"])

        allowed_waves = set(policy["allowed_expiration_milestones"])
        actual_divergent = 0
        for field in fields:
            div = field.get("divergence") or {}
            if div.get("has_divergence"):
                actual_divergent += 1
                self.assertIn(div.get("expires_wave"), allowed_waves, field.get("field_id"))
        self.assertEqual(actual_divergent, summary["divergent_fields"])

    def test_core_runner_objects_work_without_native_binaries(self) -> None:
        cfg = resolve_config()
        self.assertEqual(cfg.repo_root, REPO_ROOT.resolve())
        self.assertEqual(cfg.effective_repo_root, REPO_ROOT.resolve())
        self.assertTrue(cfg.specs_dir.is_dir())
        self.assertTrue(cfg.fixtures_dir.is_dir())

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            ext_root = td_path / "ext_wt"
            (ext_root / "lutools/build-macos").mkdir(parents=True)
            (ext_root / "RawLabMac/tests/lib").mkdir(parents=True)
            (ext_root / "RawLabMac/tests/lib/compile.sh").write_text("#!/bin/sh\n", encoding="utf-8")
            custom_tmp = td_path / "custom_tmp"
            prev_tmp = os.environ.get("RAWLAB_E2E_TMP_ROOT")
            os.environ["RAWLAB_E2E_TMP_ROOT"] = str(custom_tmp)
            try:
                cfg_ext = resolve_config(build_dir=ext_root / "lutools/build-macos")
                expected_tmp = canonical_mac_path(custom_tmp)
                expected_ext_root = canonical_mac_path(ext_root)
                self.assertEqual(cfg_ext.tmp_root, expected_tmp)
                self.assertNotEqual(cfg_ext.bin_dir, cfg.bin_dir)
                self.assertEqual(cfg_ext.bin_dir.parent, expected_tmp / "bin")
                self.assertEqual(cfg_ext.work_dir, expected_tmp / "work")
                self.assertEqual(cfg_ext.effective_repo_root, expected_ext_root)
                self.assertEqual(resolve_build_repo_root(cfg_ext), expected_ext_root)
                # Absent subdirs in external worktree fall back cleanly to repo_root
                self.assertEqual(cfg_ext.specs_dir, cfg_ext.repo_root / "Shared/specs")
                self.assertEqual(cfg_ext.shared_fixtures_dir, cfg_ext.repo_root / "Shared/fixtures")
            finally:
                if prev_tmp is None:
                    os.environ.pop("RAWLAB_E2E_TMP_ROOT", None)
                else:
                    os.environ["RAWLAB_E2E_TMP_ROOT"] = prev_tmp

        store = TelemetryStore()
        ctrl_base = PhaseController(nodeid="suite::test_t1_f01_01", telemetry=store, phase=PHASE_BASELINE, test_id="T1-F01-01")
        ctrl_post = PhaseController(nodeid="suite::test_t1_f01_03", telemetry=store, phase=PHASE_POST_OPT, test_id="T1-F01-03")
        ctrl_base.record_metrics(elapsed_ms=12.5)
        ctrl_post.record_metrics(elapsed_ms=4.2)
        store.finalize_outcome("suite::test_t1_f01_01", status="PASS", duration_ms=12.5, test_id="T1-F01-01")
        store.finalize_outcome("suite::test_t1_f01_03", status="PASS", duration_ms=4.2, test_id="T1-F01-03")

        payload = build_report_payload(
            telemetry=store,
            repo_root=cfg.repo_root,
            build_dir=cfg.build_dir,
            phase=PHASE_BASELINE,
            fail_on_strict=False,
            require_all_hw=False,
            win_profiles=(),
        )
        self.assertEqual(payload["summary"]["total"], 2)
        self.assertEqual(payload["summary"]["PASS"], 2)
        md = render_markdown_report(payload)
        self.assertIn("T1-F01-01", md)

    def test_canonical_mac_path_and_effective_repo_assets(self) -> None:
        # Cross-platform unit check of Darwin /private-prefix stripping semantics
        with mock.patch.object(config_mod.sys, "platform", "darwin"):
            for raw, expected in (
                ("/private/var", "/var"),
                ("/private/var/folders/x/e2e_tmp", "/var/folders/x/e2e_tmp"),
                ("/private/tmp", "/tmp"),
                ("/private/tmp/probe_e2e", "/tmp/probe_e2e"),
                ("/private/etc", "/etc"),
                ("/private/etc/hosts", "/etc/hosts"),
                ("/private/var_other/keep", "/private/var_other/keep"),
                ("/opt/rawtools/build", "/opt/rawtools/build"),
            ):
                with mock.patch.object(Path, "resolve", autospec=True, side_effect=lambda p, r=raw: Path(r)):
                    self.assertEqual(canonical_mac_path(Path(raw)), Path(expected))

        # Live Darwin symlink resolution check (/var, /private/var, /tmp, /private/tmp, /etc)
        if sys.platform == "darwin":
            self.assertEqual(canonical_mac_path(Path("/var")), Path("/var"))
            self.assertEqual(canonical_mac_path(Path("/private/var")), Path("/var"))
            self.assertEqual(canonical_mac_path(Path("/tmp")), Path("/tmp"))
            self.assertEqual(canonical_mac_path(Path("/private/tmp")), Path("/tmp"))
            self.assertEqual(canonical_mac_path(Path("/etc")), Path("/etc"))
            self.assertEqual(canonical_mac_path(Path("/private/etc")), Path("/etc"))

            prev_tmp = os.environ.get("RAWLAB_E2E_TMP_ROOT")
            try:
                with tempfile.TemporaryDirectory() as td:
                    td_var = canonical_mac_path(Path(td))
                    td_priv = Path("/private") / td_var.relative_to("/")
                    for cand in (td_var / "e2e_tmp", td_priv / "e2e_tmp"):
                        os.environ["RAWLAB_E2E_TMP_ROOT"] = str(cand)
                        cfg_t = resolve_config()
                        self.assertEqual(cfg_t.tmp_root, td_var / "e2e_tmp")
                        self.assertEqual(cfg_t.work_dir, td_var / "e2e_tmp/work")
                        self.assertFalse(str(cfg_t.tmp_root).startswith("/private/"))
                os.environ["RAWLAB_E2E_TMP_ROOT"] = "/tmp/rawlab_e2e_contract_probe"
                cfg_tmp = resolve_config()
                self.assertEqual(cfg_tmp.tmp_root, Path("/tmp/rawlab_e2e_contract_probe"))
            finally:
                if prev_tmp is None:
                    os.environ.pop("RAWLAB_E2E_TMP_ROOT", None)
                else:
                    os.environ["RAWLAB_E2E_TMP_ROOT"] = prev_tmp

        # Asset & spec directory resolution prefers effective_repo_root when present
        with tempfile.TemporaryDirectory() as td:
            ext_root = canonical_mac_path(Path(td)) / "ext_wt"
            (ext_root / "lutools/build-macos").mkdir(parents=True)
            (ext_root / "RawLabMac/tests/lib").mkdir(parents=True)
            (ext_root / "RawLabMac/tests/lib/compile.sh").write_text("#!/bin/sh\n", encoding="utf-8")
            for rel in (
                "lutools/tests/fixtures",
                "Shared/fixtures",
                "Shared/specs",
                "lutools/third_party/lensfun/version_1",
                "Shared/BundledLooks",
                "lutools/flog-2-new",
            ):
                (ext_root / rel).mkdir(parents=True, exist_ok=True)

            cfg_ext = resolve_config(build_dir=ext_root / "lutools/build-macos")
            self.assertEqual(cfg_ext.effective_repo_root, ext_root)
            self.assertEqual(cfg_ext.fixtures_dir, ext_root / "lutools/tests/fixtures")
            self.assertEqual(cfg_ext.shared_fixtures_dir, ext_root / "Shared/fixtures")
            self.assertEqual(cfg_ext.specs_dir, ext_root / "Shared/specs")
            self.assertEqual(cfg_ext.lens_db_dir, ext_root / "lutools/third_party/lensfun/version_1")
            self.assertEqual(cfg_ext.bundled_looks_dir, ext_root / "Shared/BundledLooks")
            self.assertEqual(cfg_ext.flog2_luts_dir, ext_root / "lutools/flog-2-new")
            self.assertEqual(cfg_ext.spec("adjustment-fields-v1.json"), ext_root / "Shared/specs/adjustment-fields-v1.json")
            self.assertEqual(cfg_ext.shared_fixture("abi-layout-v1.json"), ext_root / "Shared/fixtures/abi-layout-v1.json")

    def test_android_unit_test_counter_and_f02_filters(self) -> None:
        self.assertIn("*HDR*", F02_ANDROID_UNIT_TEST_FILTERS)
        self.assertIn("*NativeFrameContractTest*", F02_ANDROID_UNIT_TEST_FILTERS)
        self.assertIn("*ProguardJniContractTest*", F02_ANDROID_UNIT_TEST_FILTERS)
        self.assertNotIn("*SonyLegacyImportSessionTest*", F02_ANDROID_UNIT_TEST_FILTERS)

        with tempfile.TemporaryDirectory() as td:
            and_dir = Path(td)
            self.assertEqual(_count_android_unit_tests(and_dir), 0)
            res_dir = and_dir / "app/build/test-results/testDebugUnitTest"
            res_dir.mkdir(parents=True)
            (res_dir / "TEST-HDRDisplayControllerTest.xml").write_text(
                '<testsuite name="HDRDisplayControllerTest" tests="9" skipped="1" failures="0" errors="0"/>\n',
                encoding="utf-8",
            )
            (res_dir / "TEST-NativeFrameContractTest.xml").write_text(
                '<testsuite name="NativeFrameContractTest" tests="1" skipped="0" failures="0" errors="0"/>\n',
                encoding="utf-8",
            )
            self.assertEqual(_count_android_unit_tests(and_dir), 9)

    def test_infra_doc_present(self) -> None:
        doc_path = E2E_ROOT / "TEST_INFRA.md"
        self.assertTrue(doc_path.is_file(), "tests/e2e_perf/TEST_INFRA.md must exist")


if __name__ == "__main__":
    unittest.main()
