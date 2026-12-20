"""Unified CLI entry point: `python3 -m tests.e2e_perf ...`."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys

import pytest

from tests.e2e_perf.catalog import ALL_CASES, FEATURES
from tests.e2e_perf.config import resolve_repo_root


def _normalize_feature(raw: str) -> str:
    s = raw.strip().upper()
    if s.startswith("F") and s[1:].isdigit():
        return f"F{int(s[1:]):02d}"
    return s


def _run_bench(argv: list[str]) -> int:
    repo_root = resolve_repo_root()
    bench_dir = repo_root / "tests/e2e_perf/bench"
    parser = argparse.ArgumentParser(
        prog="python3 -m tests.e2e_perf bench",
        description="Delegate to reproducible Before/After benchmark runners under tests/e2e_perf/bench/.",
    )
    parser.add_argument(
        "--target",
        choices=("mac", "win", "mobile", "mcp", "report", "compare"),
        default="mac",
        help="Benchmark runner target (default: mac)",
    )
    parser.add_argument(
        "--compare",
        action="store_true",
        help="Run R-PERF-2 A/B benchmark comparator (scripts/perf/compare_bench.py)",
    )
    known, forwarded = parser.parse_known_args(argv)

    if known.compare or known.target == "compare":
        cmd = [sys.executable, str(repo_root / "scripts/perf/compare_bench.py"), *forwarded]
        env = {**os.environ, "PYTHONPATH": str(repo_root)}
        proc = subprocess.run(cmd, cwd=str(repo_root), env=env, check=False)
        return proc.returncode

    target_map = {
        "mac": [sys.executable, str(bench_dir / "run_mac_baseline.py")],
        "win": [sys.executable, str(bench_dir / "run_windows_baseline.py")],
        "mobile": ["bash", str(bench_dir / "run_mobile_baseline.sh")],
        "mcp": [sys.executable, str(bench_dir / "mcp_bench.py")],
        "report": [sys.executable, str(bench_dir / "generate_baseline_report.py")],
    }
    cmd = [*target_map[known.target], *forwarded]
    env = {**os.environ, "PYTHONPATH": str(repo_root)}
    proc = subprocess.run(cmd, cwd=str(repo_root), env=env, check=False)
    return proc.returncode


def main(argv: list[str] | None = None) -> int:
    args_list = list(sys.argv[1:] if argv is None else argv)
    if args_list[:1] == ["bench"]:
        return _run_bench(args_list[1:])

    parser = argparse.ArgumentParser(
        prog="python3 -m tests.e2e_perf",
        description="Run RawLab Opaque-Box E2E test suites (Tiers 1-4, Features F01-F20).",
    )
    parser.add_argument(
        "--phase",
        choices=("baseline", "post_opt"),
        default="baseline",
        help="Execution phase policy (default: baseline)",
    )
    parser.add_argument(
        "--build-dir",
        default="lutools/build-macos",
        help="Native core build directory containing sony2fuji and libsony2fuji_core (default: lutools/build-macos)",
    )
    parser.add_argument(
        "--tiers",
        default="1,2",
        help="Comma-separated tiers to run (1,2,3,4 or 'all'; default: 1,2)",
    )
    parser.add_argument(
        "--feature",
        action="append",
        default=[],
        help="Filter by feature ID (F01..F20 or comma-separated list). May be repeated.",
    )
    parser.add_argument(
        "--win-profiles",
        default="",
        help="Comma-separated remote Windows profiles to execute (e.g., 207,125)",
    )
    parser.add_argument(
        "--require-all-hw",
        action="store_true",
        help="Fail instead of emitting PENDING_HW when physical mobile hardware is absent",
    )
    parser.add_argument(
        "--fail-on-strict",
        action="store_true",
        help="Treat POST_OPT_STRICT failures as hard FAIL even in --phase baseline",
    )
    parser.add_argument(
        "--report-dir",
        default="",
        help="Override report directory (default: .cache/tmp/e2e_perf/reports)",
    )
    parser.add_argument(
        "--pytest-args",
        default="",
        help="Extra arguments forwarded verbatim to pytest",
    )
    parser.add_argument(
        "--list-cases",
        action="store_true",
        help="Print matching catalog test cases and exit",
    )

    ns = parser.parse_args(args_list)
    repo_root = resolve_repo_root()
    e2e_root = repo_root / "tests/e2e_perf"

    if ns.tiers.strip().lower() == "all":
        tiers_str = "1,2,3,4"
    else:
        tiers_str = ",".join(t.strip() for t in ns.tiers.split(",") if t.strip())

    features_norm: list[str] = []
    for raw in ns.feature:
        for tok in raw.split(","):
            if tok.strip():
                norm = _normalize_feature(tok)
                if norm not in FEATURES:
                    parser.error(f"Unknown feature {tok!r}; expected F01..F20")
                features_norm.append(norm)
    features_str = ",".join(dict.fromkeys(features_norm))

    if ns.list_cases:
        allowed_tiers = {int(t) for t in tiers_str.split(",") if t}
        allowed_features = set(features_norm) if features_norm else set(FEATURES)
        matched = [c for c in ALL_CASES if c.tier in allowed_tiers and c.feature in allowed_features]
        for c in matched:
            print(f"{c.id}\tT{c.tier}\t{c.feature}\t{c.phase_policy}\t{','.join(c.channels)}\t{c.title}")
        print(f"Total matched: {len(matched)}")
        return 0

    pytest_cmd = [
        "-c",
        str(e2e_root / "pytest_e2e.ini"),
        str(e2e_root / "suites"),
        f"--e2e-phase={ns.phase}",
        f"--e2e-build-dir={ns.build_dir}",
        f"--e2e-tiers={tiers_str}",
    ]
    if features_str:
        pytest_cmd.append(f"--e2e-features={features_str}")
    if ns.win_profiles.strip():
        pytest_cmd.append(f"--e2e-win-profiles={ns.win_profiles.strip()}")
    if ns.require_all_hw:
        pytest_cmd.append("--e2e-require-all-hw")
    if ns.fail_on_strict:
        pytest_cmd.append("--e2e-fail-on-strict")
    if ns.report_dir.strip():
        pytest_cmd.append(f"--e2e-report-dir={ns.report_dir.strip()}")
    if ns.pytest_args.strip():
        pytest_cmd.extend(shlex.split(ns.pytest_args))

    return int(pytest.main(pytest_cmd))


if __name__ == "__main__":
    raise SystemExit(main())
