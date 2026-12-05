"""Structured JSON, Markdown, and JUnit XML report emitters for E2E test runs."""

from __future__ import annotations

from dataclasses import asdict
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
from typing import Any
import xml.etree.ElementTree as ET

from tests.e2e_perf.phase import (
    STATUS_FAIL,
    STATUS_PASS,
    STATUS_PENDING_ENV,
    STATUS_PENDING_HW,
    STATUS_SKIP,
    STATUS_XFAIL,
    STATUS_XPASS,
    TelemetryStore,
)


ALL_STATUSES = (
    STATUS_PASS,
    STATUS_FAIL,
    STATUS_XFAIL,
    STATUS_XPASS,
    STATUS_PENDING_HW,
    STATUS_PENDING_ENV,
    STATUS_SKIP,
)


def _git_meta(repo_root: Path) -> tuple[str, str]:
    head = ""
    branch = ""
    try:
        head = subprocess.check_output(
            ["git", "-C", str(repo_root), "rev-parse", "HEAD"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
        branch = subprocess.check_output(
            ["git", "-C", str(repo_root), "rev-parse", "--abbrev-ref", "HEAD"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
    except (OSError, subprocess.CalledProcessError):
        pass
    return head, branch


def build_report_payload(
    *,
    telemetry: TelemetryStore,
    repo_root: Path,
    build_dir: Path,
    phase: str,
    fail_on_strict: bool,
    require_all_hw: bool,
    win_profiles: tuple[str, ...],
) -> dict[str, Any]:
    counts: dict[str, int] = {s: 0 for s in ALL_STATUSES}
    records: list[dict[str, Any]] = []

    for nodeid in sorted(telemetry.entries):
        entry = telemetry.entries[nodeid]
        status = entry.status or STATUS_SKIP
        counts[status] = counts.get(status, 0) + 1
        records.append(
            {
                "nodeid": entry.nodeid,
                "test_id": entry.test_id,
                "feature": entry.feature,
                "tier": entry.tier,
                "phase_policy": entry.phase_policy,
                "status": status,
                "duration_ms": entry.duration_ms,
                "reason": entry.reason,
                "device": entry.device,
                "probe_stdout": entry.probe_stdout,
                "telemetry": entry.metrics,
            }
        )

    head, branch = _git_meta(repo_root)
    return {
        "generated_at_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "phase": phase,
        "fail_on_strict": fail_on_strict,
        "require_all_hw": require_all_hw,
        "win_profiles": list(win_profiles),
        "git_head": head,
        "git_branch": branch,
        "build_dir": str(build_dir),
        "summary": {
            "total": len(records),
            **counts,
        },
        "tests": records,
    }


def render_markdown_report(payload: dict[str, Any]) -> str:
    summary = payload["summary"]
    lines = [
        "# RawLab Opaque-Box E2E Test Report",
        "",
        f"- **Generated (UTC)**: `{payload['generated_at_utc']}`",
        f"- **Phase**: `{payload['phase']}` (`fail_on_strict={payload['fail_on_strict']}`, `require_all_hw={payload['require_all_hw']}`)",
        f"- **Branch / Commit**: `{payload['git_branch']}` @ `{payload['git_head'][:12] if payload['git_head'] else 'unknown'}`",
        f"- **Build Dir**: `{payload['build_dir']}`",
        f"- **Windows Profiles**: `{', '.join(payload['win_profiles']) or 'none'}`",
        "",
        "## Summary Counts",
        "",
        "| Total | PASS | FAIL | XFAIL | XPASS | PENDING_HW | PENDING_ENV | SKIP |",
        "|---:|---:|---:|---:|---:|---:|---:|---:|",
        (
            f"| {summary['total']} | {summary['PASS']} | {summary['FAIL']} | "
            f"{summary['XFAIL']} | {summary['XPASS']} | {summary['PENDING_HW']} | "
            f"{summary['PENDING_ENV']} | {summary['SKIP']} |"
        ),
        "",
    ]

    failures = [t for t in payload["tests"] if t["status"] in (STATUS_FAIL, STATUS_XPASS)]
    if failures:
        lines.extend(["## Failures & Strict XPASS", ""])
        for item in failures:
            lines.append(f"- **{item['test_id'] or item['nodeid']}** (`{item['status']}`): {item['reason']}")
        lines.append("")

    pending = [t for t in payload["tests"] if t["status"] in (STATUS_PENDING_HW, STATUS_PENDING_ENV)]
    if pending:
        lines.extend(["## Pending Hardware / Remote Environment Gates", ""])
        for item in pending:
            lines.append(
                f"- **{item['test_id'] or item['nodeid']}** (`{item['status']}`, `{item['device']}`): {item['reason']}"
            )
        lines.append("")

    lines.extend([
        "## Per-Test Telemetry",
        "",
        "| Test ID | Feature | Tier | Policy | Status | Duration (ms) | Key Telemetry |",
        "|---|---|---:|---|---|---:|---|",
    ])
    for item in payload["tests"]:
        tid = item["test_id"] or item["nodeid"]
        telem_str = ", ".join(f"{k}={v}" for k, v in sorted(item["telemetry"].items()))
        if len(telem_str) > 120:
            telem_str = telem_str[:117] + "..."
        lines.append(
            f"| `{tid}` | `{item['feature'] or '-'}` | {item['tier']} | `{item['phase_policy']}` | "
            f"`{item['status']}` | {item['duration_ms']:.1f} | {telem_str or '-'} |"
        )
    lines.append("")
    return "\n".join(lines)


def write_junit_xml(payload: dict[str, Any], out_path: Path) -> None:
    summary = payload["summary"]
    total_time_s = sum(t["duration_ms"] for t in payload["tests"]) / 1000.0
    suite = ET.Element(
        "testsuite",
        attrib={
            "name": "rawlab_e2e_perf",
            "tests": str(summary["total"]),
            "failures": str(summary["FAIL"] + summary["XPASS"]),
            "skipped": str(summary["PENDING_HW"] + summary["PENDING_ENV"] + summary["SKIP"] + summary["XFAIL"]),
            "time": f"{total_time_s:.3f}",
        },
    )
    for item in payload["tests"]:
        tc = ET.SubElement(
            suite,
            "testcase",
            attrib={
                "classname": item["nodeid"].split("::", 1)[0],
                "name": item["test_id"] or item["nodeid"],
                "time": f"{item['duration_ms'] / 1000.0:.3f}",
            },
        )
        status = item["status"]
        if status in (STATUS_FAIL, STATUS_XPASS):
            fail_el = ET.SubElement(tc, "failure", attrib={"message": item["reason"] or status, "type": status})
            fail_el.text = item["reason"] or status
        elif status in (STATUS_XFAIL, STATUS_PENDING_HW, STATUS_PENDING_ENV, STATUS_SKIP):
            skip_el = ET.SubElement(tc, "skipped", attrib={"message": item["reason"] or status, "type": status})
            skip_el.text = item["reason"] or status

    tree = ET.ElementTree(suite)
    ET.indent(tree, space="  ")
    tree.write(out_path, encoding="utf-8", xml_declaration=True)


def emit_reports(
    *,
    reports_dir: Path,
    telemetry: TelemetryStore,
    repo_root: Path,
    build_dir: Path,
    phase: str,
    fail_on_strict: bool,
    require_all_hw: bool,
    win_profiles: tuple[str, ...],
) -> tuple[Path, Path, Path]:
    reports_dir.mkdir(parents=True, exist_ok=True)
    payload = build_report_payload(
        telemetry=telemetry,
        repo_root=repo_root,
        build_dir=build_dir,
        phase=phase,
        fail_on_strict=fail_on_strict,
        require_all_hw=require_all_hw,
        win_profiles=win_profiles,
    )
    json_path = reports_dir / "e2e_report.json"
    md_path = reports_dir / "e2e_report.md"
    junit_path = reports_dir / "junit.xml"

    json_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    md_path.write_text(render_markdown_report(payload), encoding="utf-8")
    write_junit_xml(payload, junit_path)
    return json_path, md_path, junit_path
