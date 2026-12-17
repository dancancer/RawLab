#!/usr/bin/env python3
"""Release gate: open the rare-format / very large RAW set on desktop and on a physical Android GPU device.

Samples come from lutools/tests/fixtures/raw-gate-samples.json (raw.pixls.us, CC0). They are never committed;
the gate finds them in --samples directories (default: the shared caches), checks size and SHA-256, and with
--fetch downloads missing ones from raw.pixls.us. A manifest sample that is missing or mismatched locally is a FAIL
row, never a skip. Bodies with no public CC0 sample at all (manifest `not_covered`) are printed as "Not covered" with
the reason and are left out of the verdict, so the gate is not permanently red over files nobody can obtain.

  python3 scripts/release/raw_gate.py --desktop-build <lutools build dir>
  python3 scripts/release/raw_gate.py --android <serial> --app-apk <app.apk> --test-apk <test.apk>

Desktop: builds raw_gate_tests in the given lutools build (BUILD_TESTING=ON) and runs `ctest -L raw_gate` with
RAWLAB_TEST_RAW_GATE_DIRECTORY (one test per sample, GPU Auto). Android: the APKs must be built with
`-I RawLabAndroid/tests/raw-gate.gradle` (isolated package com.rawlab.android.rawgate, so the user's install and
data are never touched); the script only uses `adb -s <serial>`, installs with `install -r -t`, never uninstalls or
clears data, pushes one sample at a time to /data/local/tmp/rawlab-raw-gate (readable by the debuggable app; the
app's external files directory is not readable for files written by adb) and deletes it afterwards. Each sample
runs once per GPU mode (default auto,force) in its own instrumentation process.
Exit status is 0 only when every manifest sample passes every requested check.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "lutools/tests/fixtures/raw-gate-samples.json"
GATE_PACKAGE = "com.rawlab.android.rawgate"
TEST_CLASS = "com.rawlab.android.engine.RawGateInstrumentedTest"
LINE = re.compile(r"RAW_GATE (id=\d+.*)$")


def shared_root() -> Path:
    try:
        common = subprocess.check_output(["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute",
                                          "--git-common-dir"], text=True, stderr=subprocess.DEVNULL).strip()
        return Path(common).parent
    except (OSError, subprocess.CalledProcessError):
        return ROOT


DEFAULT_SAMPLE_DIRS = [shared_root() / ".cache/shared/raw-gate-2026-12",
                       shared_root() / ".cache/shared/raw-reference/raw-pixls-large-20261022"]


def load_manifest(path: Path = MANIFEST) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def resolve_samples(manifest: dict, directories: list[Path], fetch: Path | None = None) -> dict[int, Path | str]:
    """Map sample id to a verified path, or to the reason it is unusable."""
    resolved: dict[int, Path | str] = {}
    for sample in manifest["samples"]:
        found = next((d / sample["file"] for d in directories if (d / sample["file"]).is_file()), None)
        if found is None and fetch is not None:
            fetch.mkdir(parents=True, exist_ok=True)
            partial = fetch / (sample["file"] + ".part")
            print(f"[raw-gate] downloading {sample['file']}", file=sys.stderr)
            with urllib.request.urlopen(sample["url"], timeout=120) as response, partial.open("wb") as out:
                shutil.copyfileobj(response, out)
            if sha256(partial) != sample["sha256"]:
                partial.unlink()
                resolved[sample["id"]] = "downloaded file SHA-256 differs from manifest"
                continue
            found = partial.rename(fetch / sample["file"])
        if found is None:
            resolved[sample["id"]] = "sample missing (" + ", ".join(str(d) for d in directories) + ")"
        elif found.stat().st_size != sample["bytes"] or sha256(found) != sample["sha256"]:
            resolved[sample["id"]] = f"size or SHA-256 differs from manifest: {found}"
        else:
            resolved[sample["id"]] = found.resolve()
    return resolved


def parse_fields(text: str) -> dict[str, str]:
    """Parse `key=value key="quoted value"` pairs from a RAW_GATE line."""
    return {k: v.strip('"') for k, v in re.findall(r'(\w+)=("[^"]*"|\S+)', text)}


def run_desktop(build: Path, staging: Path, samples: list[dict], paths: dict) -> dict[int, dict[str, str]]:
    # 样片目录只经环境变量传给本次 ctest；缓存变量保持为空，构建目录之后照常跳过这些测试，
    # 不会指向已删除的临时目录。
    subprocess.run(["cmake", "-S", str(ROOT / "lutools"), "-B", str(build), "-DSONY2FUJI_TEST_RAW_GATE_DIRECTORY="],
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["cmake", "--build", str(build), "--target", "raw_gate_tests"], check=True,
                   stdout=subprocess.DEVNULL)
    ctest = subprocess.run(["ctest", "--test-dir", str(build), "-L", "raw_gate", "-V", "--timeout", "1800"],
                           text=True, capture_output=True,
                           env={**os.environ, "RAWLAB_TEST_RAW_GATE_DIRECTORY": str(staging)})
    (build / "raw-gate-ctest.log").write_text(ctest.stdout + ctest.stderr, encoding="utf-8")
    results: dict[int, dict[str, str]] = {}
    for line in ctest.stdout.splitlines():
        if match := LINE.search(line):
            fields = parse_fields(match.group(1))
            results[int(fields["id"])] = fields
    for sample in samples:
        if not isinstance(paths[sample["id"]], Path):
            results[sample["id"]] = {"result": "FAIL", "reason": paths[sample["id"]]}
            continue
        status = re.search(rf"raw_gate_{sample['id']} \.+\s*(\S.*?)\s+[\d.]+ sec", ctest.stdout)
        row = results.setdefault(sample["id"], {"result": "FAIL"})
        if status and "Passed" not in status.group(1):
            row["result"] = "FAIL"
            row.setdefault("reason", f"ctest: {status.group(1)}")
        elif not status:
            row.update(result="FAIL", reason="ctest did not run the test")
    return results


class Device:
    def __init__(self, serial: str):
        sdk = Path(os.environ.get("ANDROID_HOME", Path.home() / "Library/Android/sdk"))
        self.adb = [str(sdk / "platform-tools/adb"), "-s", serial]
        self.apkanalyzer = sdk / "cmdline-tools/latest/bin/apkanalyzer"

    def run(self, *args: str, timeout: int = 600, check: bool = True) -> str:
        return subprocess.run(self.adb + list(args), text=True, capture_output=True, timeout=timeout,
                              check=check).stdout

    def shell(self, command: str, **kwargs) -> str:
        return self.run("shell", command, **kwargs)


def run_android(device: Device, app_apk: Path, test_apk: Path, samples: list[dict], paths: dict,
                modes: list[str], log_dir: Path) -> dict[tuple[int, str], dict[str, str]]:
    for apk, expected in ((app_apk, GATE_PACKAGE), (test_apk, GATE_PACKAGE + ".test")):
        actual = subprocess.check_output([str(device.apkanalyzer), "manifest", "application-id", str(apk)],
                                         text=True).strip()
        if actual != expected:
            raise SystemExit(f"Refusing {apk}: application id {actual}, expected {expected}. "
                             "Build with -I RawLabAndroid/tests/raw-gate.gradle so the user's install is untouched.")
    device.run("install", "-r", "-t", str(app_apk), timeout=900)
    device.run("install", "-r", "-t", str(test_apk), timeout=900)
    remote = "/data/local/tmp/rawlab-raw-gate"
    results: dict[tuple[int, str], dict[str, str]] = {}
    try:
        device.shell(f"mkdir -p {remote}")
        for sample in samples:
            path = paths[sample["id"]]
            if not isinstance(path, Path):
                for mode in modes:
                    results[(sample["id"], mode)] = {"result": "FAIL", "reason": path}
                continue
            device.run("push", str(path), f"{remote}/{sample['file']}", timeout=1800)
            for mode in modes:
                device.shell(f"am force-stop {GATE_PACKAGE}")
                output = device.run(
                    "shell", "am", "instrument", "-w", "-r", "-e", "class", f"{TEST_CLASS}",
                    "-e", "rawGateDir", remote, "-e", "rawGateFile", sample["file"],
                    "-e", "rawGateId", str(sample["id"]), "-e", "rawGateMode", mode,
                    "-e", "rawGateBytes", str(sample["bytes"]), "-e", "rawGateSha256", sample["sha256"],
                    "-e", "rawGateMegapixels", str(sample["megapixels"]),
                    f"{GATE_PACKAGE}.test/androidx.test.runner.AndroidJUnitRunner", timeout=3600, check=False)
                (log_dir / f"android-{sample['id']}-{mode}.log").write_text(output, encoding="utf-8")
                row = {"result": "FAIL", "reason": "no RAW_GATE line (process crashed or was killed)"}
                for line in output.splitlines():
                    if match := LINE.search(line):
                        row = parse_fields(match.group(1))
                if "Process crashed" in output or "INSTRUMENTATION_FAILED" in output or \
                        not re.search(r"^OK \(1 test\)", output, re.M):
                    row["result"] = "FAIL"
                    if "Process crashed" in output:
                        row["reason"] = (row.get("reason", "") + " process crashed").strip()
                results[(sample["id"], mode)] = enforce_force_gpu(row, mode)
            device.shell(f"rm -f '{remote}/{sample['file']}'")
    finally:
        device.shell(f"am force-stop {GATE_PACKAGE}", check=False)
        device.shell(f"rm -rf {remote}", check=False)
    return results


def enforce_force_gpu(row: dict[str, str], mode: str) -> dict[str, str]:
    """Force must fail rather than fall back, so a passing Force row that reports CPU is a fake GPU pass."""
    if mode == "force" and row.get("result") == "PASS" and \
            {row.get("preview_backend"), row.get("export_backend")} != {"gles"}:
        row = {**row, "result": "FAIL", "reason": "Force reported a non-GPU backend"}
    return row


def cell(row: dict[str, str] | None, *keys: str) -> str:
    if row is None:
        return "-"
    if row.get("result") != "PASS":
        return f"FAIL {row.get('stage', '')} {row.get('reason', '')}".strip()
    return "PASS " + " ".join(row.get(k, "?") for k in keys)


def table(manifest: dict, desktop: dict | None, android: dict | None, modes: list[str]) -> tuple[str, bool]:
    header = ["id", "camera", "MP"] + (["desktop (preview/export backend, ms)"] if desktop is not None else [])
    header += [f"android {m} (preview/export backend, ms, peak RSS MB)" for m in modes] if android is not None else []
    header += ["known issues"]
    rows, ok = [header], True
    for sample in manifest["samples"]:
        row = [str(sample["id"]), sample["camera"], str(sample["megapixels"])]
        if desktop is not None:
            d = desktop.get(sample["id"])
            ok &= bool(d and d.get("result") == "PASS")
            row.append(cell(d, "preview_backend", "export_backend", "preview_ms", "export_ms"))
        for mode in modes if android is not None else []:
            a = android.get((sample["id"], mode))
            ok &= bool(a and a.get("result") == "PASS")
            row.append(cell(a, "preview_backend", "export_backend", "preview_ms", "export_ms", "peak_rss_mb"))
        row.append(", ".join(f"#{n}" for n in sample.get("known_issues", [])) or "-")
        rows.append(row)
    lines = ["| " + " | ".join(r) + " |" for r in rows]
    lines.insert(1, "|" + "---|" * len(header))
    # 没有公开样片的机型无法补齐，计入判定只会让门禁常红而被忽视；照实列出，不影响 ok。
    for gap in manifest.get("not_covered", []):
        lines.append(f"\nNot covered (no public sample; not part of the verdict): {gap['camera']} - {gap['reason']}")
    return "\n".join(lines), ok


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--samples", type=Path, action="append", help="sample directory (repeatable)")
    parser.add_argument("--fetch", type=Path, help="download missing samples from raw.pixls.us into this directory")
    parser.add_argument("--desktop-build", type=Path, help="lutools build directory configured with BUILD_TESTING=ON")
    parser.add_argument("--android", metavar="SERIAL", help="explicit adb serial of the physical device")
    parser.add_argument("--app-apk", type=Path)
    parser.add_argument("--test-apk", type=Path)
    parser.add_argument("--modes", default="auto,force", help="Android GPU modes (auto,force,cpu)")
    parser.add_argument("--out", type=Path, default=ROOT / ".cache/tmp/raw-gate")
    args = parser.parse_args(argv)
    if not args.desktop_build and not args.android:
        parser.error("choose --desktop-build and/or --android")
    if args.android and not (args.app_apk and args.test_apk):
        parser.error("--android needs --app-apk and --test-apk")
    modes = [m for m in args.modes.split(",") if m]
    if not modes or any(m not in {"auto", "force", "cpu"} for m in modes):
        parser.error("--modes takes auto, force and/or cpu")
    manifest = load_manifest()
    directories = args.samples or DEFAULT_SAMPLE_DIRS
    if args.fetch:
        directories = [*directories, args.fetch]
    paths = resolve_samples(manifest, directories, args.fetch)
    args.out.mkdir(parents=True, exist_ok=True)
    staging = args.out / "samples"
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir()
    for sample in manifest["samples"]:
        if isinstance(paths[sample["id"]], Path):
            (staging / sample["file"]).symlink_to(paths[sample["id"]])
    desktop = android = None
    if args.desktop_build:
        desktop = run_desktop(args.desktop_build.resolve(), staging.resolve(), manifest["samples"], paths)
    if args.android:
        device = Device(args.android)
        print("[raw-gate] device:", device.shell("getprop ro.product.model").strip(),
              "Android", device.shell("getprop ro.build.version.release").strip(),
              device.shell("dumpsys SurfaceFlinger | grep -m1 GLES:", check=False).strip(), file=sys.stderr)
        android = run_android(device, args.app_apk, args.test_apk, manifest["samples"], paths, modes, args.out)
    text, ok = table(manifest, desktop, android, modes)
    print(text)
    print(f"\nraw gate: {'PASS' if ok else 'FAIL'}")
    shutil.rmtree(staging, ignore_errors=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
