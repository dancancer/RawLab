"""Pytest configuration, CLI options, driver fixtures, and report hooks for E2E suites."""

from __future__ import annotations

import os
from pathlib import Path
import re
import time
from typing import Iterator
import pytest

from tests.e2e_perf.catalog import CASE_BY_ID, PARITY_ALWAYS, POST_OPT_STRICT
from tests.e2e_perf.config import E2EConfig, resolve_config
from tests.e2e_perf.drivers import image_oracle
from tests.e2e_perf.drivers.cabi_driver import CabiDriver
from tests.e2e_perf.drivers.cli_driver import CliDriver
from tests.e2e_perf.drivers.client_runners import ClientRunners, MacProbeDriver
from tests.e2e_perf.drivers.mcp_driver import McpDriverFactory
from tests.e2e_perf.phase import (
    PHASE_BASELINE,
    PHASE_POST_OPT,
    STATUS_FAIL,
    STATUS_PASS,
    STATUS_PENDING_ENV,
    STATUS_PENDING_HW,
    STATUS_SKIP,
    STATUS_XFAIL,
    STATUS_XPASS,
    PhaseController,
    TelemetryStore,
)
from tests.e2e_perf.reporters import emit_reports

_CASE_ID_RE = re.compile(r"\b(T[1-4](?:-F\d{2})?-\d{2})\b", re.IGNORECASE)


def pytest_addoption(parser: pytest.Parser) -> None:
    group = parser.getgroup("rawlab_e2e", "RawLab Opaque-Box E2E options")
    group.addoption("--e2e-phase", action="store", default=PHASE_BASELINE, choices=(PHASE_BASELINE, PHASE_POST_OPT))
    group.addoption("--e2e-build-dir", action="store", default="lutools/build-macos")
    group.addoption("--e2e-tiers", action="store", default="1,2")
    group.addoption("--e2e-features", action="store", default="")
    group.addoption("--e2e-win-profiles", action="store", default="")
    group.addoption("--e2e-require-all-hw", action="store_true", default=False)
    group.addoption("--e2e-fail-on-strict", action="store_true", default=False)
    group.addoption("--e2e-report-dir", action="store", default="")


def _infer_case_id(item: pytest.Item) -> str:
    # 1. Explicit marker or docstring/name match
    for text in (item.name, item.nodeid, getattr(item.obj, "__doc__", "") or ""):
        m = _CASE_ID_RE.search(text.replace("_", "-"))
        if m:
            cand = m.group(1).upper()
            if cand in CASE_BY_ID:
                return cand
    return ""


def _parse_tier_filter(raw: str) -> set[int]:
    if not raw or raw.strip().lower() == "all":
        return {1, 2, 3, 4}
    return {int(tok.strip()) for tok in raw.split(",") if tok.strip()}


def _parse_feature_filter(raw: str) -> set[str]:
    if not raw.strip():
        return set()
    out: set[str] = set()
    for tok in raw.split(","):
        s = tok.strip().upper()
        if not s:
            continue
        if s.startswith("F") and s[1:].isdigit():
            s = f"F{int(s[1:]):02d}"
        out.add(s)
    return out


def pytest_collection_modifyitems(config: pytest.Config, items: list[pytest.Item]) -> None:
    allowed_tiers = _parse_tier_filter(str(config.getoption("--e2e-tiers")))
    allowed_features = _parse_feature_filter(str(config.getoption("--e2e-features")))

    selected: list[pytest.Item] = []
    deselected: list[pytest.Item] = []

    for item in items:
        item_tiers: set[int] = set()
        for t in (1, 2, 3, 4):
            if item.get_closest_marker(f"tier{t}") is not None:
                item_tiers.add(t)

        item_features: set[str] = set()
        for marker in item.iter_markers(name="feature"):
            if marker.args:
                val = str(marker.args[0]).upper()
                if val.startswith("F") and val[1:].isdigit():
                    val = f"F{int(val[1:]):02d}"
                item_features.add(val)

        case_id = _infer_case_id(item)
        if case_id and case_id in CASE_BY_ID:
            spec = CASE_BY_ID[case_id]
            if not item_tiers:
                item_tiers.add(spec.tier)
            if not item_features:
                item_features.add(spec.feature)

        tier_ok = (not item_tiers) or bool(item_tiers & allowed_tiers)
        feature_ok = (not allowed_features) or bool(item_features & allowed_features)
        if tier_ok and feature_ok:
            selected.append(item)
        else:
            deselected.append(item)

    if deselected:
        config.hook.pytest_deselected(items=deselected)
        items[:] = selected


def pytest_configure(config: pytest.Config) -> None:
    config._rawlab_telemetry = TelemetryStore()  # type: ignore[attr-defined]
    config._rawlab_start_times = {}  # type: ignore[attr-defined]


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item: pytest.Item, call: pytest.CallInfo[None]) -> Iterator[None]:
    if call.when == "call":
        item.config._rawlab_start_times[item.nodeid] = call.start  # type: ignore[attr-defined]
    outcome = yield
    rep = outcome.get_result()
    telemetry: TelemetryStore = item.config._rawlab_telemetry  # type: ignore[attr-defined]

    if rep.when == "call" or (rep.when == "setup" and rep.outcome != "passed"):
        case_id = _infer_case_id(item)
        spec = CASE_BY_ID.get(case_id) if case_id else None
        entry = telemetry.ensure(item.nodeid, test_id=case_id)

        policy = entry.phase_policy
        if item.get_closest_marker("post_opt_strict") is not None:
            policy = POST_OPT_STRICT
        elif spec is not None:
            policy = spec.phase_policy

        feature = entry.feature or (spec.feature if spec else "")
        tier = entry.tier or (spec.tier if spec else 0)
        if not feature:
            m = item.get_closest_marker("feature")
            if m and m.args:
                feature = str(m.args[0]).upper()
        if not tier:
            for t in (1, 2, 3, 4):
                if item.get_closest_marker(f"tier{t}") is not None:
                    tier = t
                    break

        longrepr_str = str(rep.longrepr or "")
        hint = entry.status_hint
        reason = entry.reason

        if rep.outcome == "skipped":
            if getattr(rep, "wasxfail", None):
                status = STATUS_XFAIL
                reason = reason or str(rep.wasxfail)
            elif hint == STATUS_PENDING_HW or "PENDING_HW" in longrepr_str:
                status = STATUS_PENDING_HW
                reason = reason or longrepr_str
            elif hint == STATUS_PENDING_ENV or "PENDING_ENV" in longrepr_str:
                status = STATUS_PENDING_ENV
                reason = reason or longrepr_str
            else:
                status = STATUS_SKIP
                reason = reason or longrepr_str
        elif rep.outcome == "failed":
            if hint == STATUS_XPASS or "XPASS(strict=True)" in longrepr_str:
                status = STATUS_XPASS
            else:
                status = STATUS_FAIL
            reason = reason or longrepr_str
        else:
            if getattr(rep, "wasxfail", None):
                status = STATUS_XPASS
            else:
                status = STATUS_PASS

        telemetry.finalize_outcome(
            item.nodeid,
            status=status,
            duration_ms=(rep.duration or 0.0) * 1000.0,
            test_id=case_id or entry.test_id,
            feature=feature,
            tier=tier,
            phase_policy=policy,
            reason=reason,
        )


def pytest_sessionfinish(session: pytest.Session, exitstatus: int) -> None:
    telemetry: TelemetryStore | None = getattr(session.config, "_rawlab_telemetry", None)
    if telemetry is None or not telemetry.entries:
        return
    cfg = resolve_config(
        build_dir=session.config.getoption("--e2e-build-dir"),
        report_dir=session.config.getoption("--e2e-report-dir") or None,
    )
    win_raw = str(session.config.getoption("--e2e-win-profiles") or "")
    win_profiles = tuple(p.strip() for p in win_raw.split(",") if p.strip())
    emit_reports(
        reports_dir=cfg.reports_dir,
        telemetry=telemetry,
        repo_root=cfg.repo_root,
        build_dir=cfg.build_dir,
        phase=str(session.config.getoption("--e2e-phase")),
        fail_on_strict=bool(session.config.getoption("--e2e-fail-on-strict")),
        require_all_hw=bool(session.config.getoption("--e2e-require-all-hw")),
        win_profiles=win_profiles,
    )


# ---- Fixtures ----


@pytest.fixture(scope="session")
def e2e_config(pytestconfig: pytest.Config) -> E2EConfig:
    cfg = resolve_config(
        build_dir=pytestconfig.getoption("--e2e-build-dir"),
        report_dir=pytestconfig.getoption("--e2e-report-dir") or None,
    )
    cfg.ensure_runtime_dirs()
    return cfg


@pytest.fixture(scope="session")
def e2e_telemetry(pytestconfig: pytest.Config) -> TelemetryStore:
    return pytestconfig._rawlab_telemetry  # type: ignore[attr-defined]


@pytest.fixture(scope="session")
def cli_driver(e2e_config: E2EConfig) -> CliDriver:
    return CliDriver(cli_path=e2e_config.cli_bin, cwd=e2e_config.effective_repo_root)


@pytest.fixture(scope="session")
def cabi_driver(e2e_config: E2EConfig) -> CabiDriver:
    return CabiDriver(config=e2e_config)


@pytest.fixture(scope="session")
def mac_probe(e2e_config: E2EConfig) -> MacProbeDriver:
    return MacProbeDriver(config=e2e_config)


@pytest.fixture(scope="session")
def mcp_driver_factory(e2e_config: E2EConfig) -> McpDriverFactory:
    return McpDriverFactory(config=e2e_config)


@pytest.fixture(scope="session")
def client_runners(e2e_config: E2EConfig, pytestconfig: pytest.Config) -> ClientRunners:
    win_raw = str(pytestconfig.getoption("--e2e-win-profiles") or "")
    win_profiles = tuple(p.strip() for p in win_raw.split(",") if p.strip())
    return ClientRunners(config=e2e_config, win_profiles=win_profiles)


@pytest.fixture(scope="session")
def oracle():
    return image_oracle


@pytest.fixture
def phase(request: pytest.FixtureRequest, e2e_telemetry: TelemetryStore) -> PhaseController:
    cfg = request.config
    win_raw = str(cfg.getoption("--e2e-win-profiles") or "")
    win_profiles = tuple(p.strip() for p in win_raw.split(",") if p.strip())
    case_id = _infer_case_id(request.node)
    return PhaseController(
        nodeid=request.node.nodeid,
        telemetry=e2e_telemetry,
        phase=str(cfg.getoption("--e2e-phase")),
        fail_on_strict=bool(cfg.getoption("--e2e-fail-on-strict")),
        require_all_hw=bool(cfg.getoption("--e2e-require-all-hw")),
        win_profiles=win_profiles,
        test_id=case_id,
    )


@pytest.fixture
def e2e_tmp(e2e_config: E2EConfig, request: pytest.FixtureRequest) -> Iterator[Path]:
    safe_name = re.sub(r"[^A-Za-z0-9._-]+", "_", request.node.name)[:64]
    work = e2e_config.work_dir / f"{safe_name}_{os.getpid()}_{time.time_ns()}"
    work.mkdir(parents=True, exist_ok=True)
    try:
        yield work
    finally:
        import shutil
        shutil.rmtree(work, ignore_errors=True)
