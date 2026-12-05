"""Two-phase execution policy engine (`baseline` vs `post_opt`) and hardware reachability honesty."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable
import pytest

from tests.e2e_perf.catalog import CASE_BY_ID, PARITY_ALWAYS, POST_OPT_STRICT

PHASE_BASELINE = "baseline"
PHASE_POST_OPT = "post_opt"
VALID_PHASES = frozenset({PHASE_BASELINE, PHASE_POST_OPT})

STATUS_PASS = "PASS"
STATUS_FAIL = "FAIL"
STATUS_XFAIL = "XFAIL"
STATUS_XPASS = "XPASS"
STATUS_PENDING_HW = "PENDING_HW"
STATUS_PENDING_ENV = "PENDING_ENV"
STATUS_SKIP = "SKIP"


@dataclass
class TestTelemetryEntry:
    nodeid: str
    test_id: str = ""
    feature: str = ""
    tier: int = 0
    phase_policy: str = PARITY_ALWAYS
    status: str = ""
    status_hint: str = ""
    duration_ms: float = 0.0
    reason: str = ""
    device: str = ""
    probe_stdout: str = ""
    metrics: dict[str, Any] = field(default_factory=dict)


class TelemetryStore:
    """Thread/session-level collector for opaque-box E2E test outcomes and metrics."""

    def __init__(self) -> None:
        self.entries: dict[str, TestTelemetryEntry] = {}

    def ensure(self, nodeid: str, test_id: str = "") -> TestTelemetryEntry:
        entry = self.entries.get(nodeid)
        if entry is None:
            spec = CASE_BY_ID.get(test_id) if test_id else None
            entry = TestTelemetryEntry(
                nodeid=nodeid,
                test_id=test_id,
                feature=spec.feature if spec else "",
                tier=spec.tier if spec else 0,
                phase_policy=spec.phase_policy if spec else PARITY_ALWAYS,
            )
            self.entries[nodeid] = entry
        elif test_id and not entry.test_id:
            entry.test_id = test_id
            spec = CASE_BY_ID.get(test_id)
            if spec:
                entry.feature = spec.feature
                entry.tier = spec.tier
                entry.phase_policy = spec.phase_policy
        return entry

    def record_metrics(self, nodeid: str, metrics: dict[str, Any], test_id: str = "") -> None:
        entry = self.ensure(nodeid, test_id=test_id)
        entry.metrics.update(metrics)

    def set_hint(
        self,
        nodeid: str,
        *,
        status_hint: str = "",
        reason: str = "",
        device: str = "",
        probe_stdout: str = "",
        test_id: str = "",
        phase_policy: str = "",
    ) -> None:
        entry = self.ensure(nodeid, test_id=test_id)
        if status_hint:
            entry.status_hint = status_hint
        if reason:
            entry.reason = reason
        if device:
            entry.device = device
        if probe_stdout:
            entry.probe_stdout = probe_stdout
        if phase_policy:
            entry.phase_policy = phase_policy

    def finalize_outcome(
        self,
        nodeid: str,
        *,
        status: str,
        duration_ms: float,
        test_id: str = "",
        feature: str = "",
        tier: int = 0,
        phase_policy: str = "",
        reason: str = "",
    ) -> None:
        entry = self.ensure(nodeid, test_id=test_id)
        entry.status = status
        entry.duration_ms = round(duration_ms, 3)
        if feature:
            entry.feature = feature
        if tier:
            entry.tier = tier
        if phase_policy:
            entry.phase_policy = phase_policy
        if reason and not entry.reason:
            entry.reason = reason


class PhaseController:
    """Per-test helper enforcing PARITY_ALWAYS, POST_OPT_STRICT, and PENDING_HW/PENDING_ENV."""

    def __init__(
        self,
        *,
        nodeid: str,
        telemetry: TelemetryStore,
        phase: str = PHASE_BASELINE,
        fail_on_strict: bool = False,
        require_all_hw: bool = False,
        win_profiles: tuple[str, ...] = (),
        test_id: str = "",
    ) -> None:
        if phase not in VALID_PHASES:
            raise ValueError(f"Invalid phase {phase!r}; expected one of {sorted(VALID_PHASES)}")
        self.nodeid = nodeid
        self.telemetry = telemetry
        self.phase = phase
        self.fail_on_strict = fail_on_strict
        self.require_all_hw = require_all_hw
        self.win_profiles = win_profiles
        self.test_id = test_id

    @property
    def is_baseline(self) -> bool:
        return self.phase == PHASE_BASELINE

    @property
    def is_post_opt(self) -> bool:
        return self.phase == PHASE_POST_OPT

    def record_metrics(self, test_id: str | None = None, **metrics: Any) -> None:
        self.telemetry.record_metrics(
            self.nodeid,
            metrics,
            test_id=test_id or self.test_id,
        )

    def strict_gate(
        self,
        test_id: str,
        check_fn: Callable[[], None],
        reason: str,
    ) -> None:
        """Execute `check_fn` genuinely in BOTH phases.

        - Under `--phase baseline` (without `--fail-on-strict`):
          - Failure -> records telemetry and raises `pytest.xfail(...)` (`XFAIL`).
          - Unexpected pass -> records `XPASS` and fails hard (`XPASS(strict=True)`).
        - Under `--phase post_opt` or `--fail-on-strict`:
          - Runs `check_fn()` directly with no xfail allowed.
        """
        self.telemetry.ensure(self.nodeid, test_id=test_id)
        self.telemetry.set_hint(self.nodeid, test_id=test_id, phase_policy=POST_OPT_STRICT)

        if self.phase == PHASE_POST_OPT or self.fail_on_strict:
            check_fn()
            return

        try:
            check_fn()
        except pytest.skip.Exception:
            raise
        except pytest.fail.Exception as exc:
            msg = f"{reason} [observed: {exc}]"
            self.telemetry.set_hint(
                self.nodeid,
                test_id=test_id,
                status_hint=STATUS_XFAIL,
                reason=msg,
                phase_policy=POST_OPT_STRICT,
            )
            pytest.xfail(msg)
        except Exception as exc:
            msg = f"{reason} [observed: {type(exc).__name__}: {exc}]"
            self.telemetry.set_hint(
                self.nodeid,
                test_id=test_id,
                status_hint=STATUS_XFAIL,
                reason=msg,
                phase_policy=POST_OPT_STRICT,
            )
            pytest.xfail(msg)

        xpass_msg = f"XPASS(strict=True) in baseline phase for {test_id}: {reason}"
        self.telemetry.set_hint(
            self.nodeid,
            test_id=test_id,
            status_hint=STATUS_XPASS,
            reason=xpass_msg,
            phase_policy=POST_OPT_STRICT,
        )
        pytest.fail(xpass_msg)

    def require_hw(
        self,
        test_id: str,
        device: str,
        available: bool,
        probe_stdout: str,
        reason: str,
    ) -> None:
        """Enforce honest reporting for unattached physical hardware gates."""
        if available:
            return
        self.telemetry.set_hint(
            self.nodeid,
            test_id=test_id,
            status_hint=STATUS_PENDING_HW,
            device=device,
            probe_stdout=probe_stdout,
            reason=reason,
        )
        if self.require_all_hw:
            pytest.fail(f"PENDING_HW (--require-all-hw): {test_id} [{device}] {reason}\n{probe_stdout}")
        pytest.skip(f"PENDING_HW [{device}]: {reason}")

    def require_env(
        self,
        test_id: str,
        env_name: str,
        available: bool,
        detail: str,
        reason: str,
    ) -> None:
        """Enforce honest reporting when optional remote environment (e.g. Windows) is unrequested."""
        if available:
            return
        self.telemetry.set_hint(
            self.nodeid,
            test_id=test_id,
            status_hint=STATUS_PENDING_ENV,
            device=env_name,
            probe_stdout=detail,
            reason=reason,
        )
        pytest.skip(f"PENDING_ENV [{env_name}]: {reason}")
