import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest


ROOT = Path(__file__).resolve().parents[2]

AX_GATE_SKIP_PAIR = "\n".join((
    "SKIP: accessibility is not trusted here; the AX checks did not run",
    "::warning::SKIP: accessibility is not trusted here; the AX checks did not run",
))


def fake_tool_script(name):
    if name == "python3":
        return (f'#!/bin/sh\ncase "$1" in *apple_models_scheduler.py) exec "{sys.executable}" "$@" ;; esac\n'
                'echo /unused/sdk\n')
    return "#!/bin/sh\necho /unused/sdk\n"


class AppleModelRunnerTests(unittest.TestCase):
    def test_cache_is_shared_within_a_run_and_removed_after_success_or_failure(self):
        with tempfile.TemporaryDirectory(prefix="rawlab model cache ") as directory:
            root = Path(directory)
            runner = root / "scripts/ci/apple-models.sh"
            runner.parent.mkdir(parents=True)
            shutil.copy2(ROOT / "scripts/ci/apple-models.sh", runner)
            shutil.copy2(ROOT / "scripts/ci/apple_models_scheduler.py", runner.parent)
            tools = root / "bin"
            tools.mkdir()
            for name in ("xcode-select", "xcrun", "python3"):
                tool = tools / name
                tool.write_text(fake_tool_script(name))
                tool.chmod(0o755)
            swift_tool = tools / "swift"
            swift_tool.write_text("#!/bin/sh\necho 'PASS: simulated swift test'\n")
            swift_tool.chmod(0o755)
            child = tools / "bash"
            child.write_text('''#!/bin/bash
set -eu
: "${RAWLAB_TRANSFER_MODULE_CACHE:?missing shared cache}"
if [[ -f "$PROBE_LOG" ]]; then
    test -f "$RAWLAB_TRANSFER_MODULE_CACHE/marker"
else
    mkdir -p "$RAWLAB_TRANSFER_MODULE_CACHE"
    touch "$RAWLAB_TRANSFER_MODULE_CACHE/marker"
fi
printf '%s\n' "$RAWLAB_TRANSFER_MODULE_CACHE" >> "$PROBE_LOG"
exit "$PROBE_EXIT"
''')
            child.chmod(0o755)
            external = root / "caller-cache"
            external.mkdir()
            sentinel = external / "keep"
            sentinel.write_text("caller-owned")
            seen = set()
            for platform, code in (("macos", 0), ("ios", 0), ("macos", 23), ("ios", 7)):
                with self.subTest(platform=platform, exit=code):
                    log = root / "calls"
                    log.unlink(missing_ok=True)
                    result = subprocess.run(["/bin/bash", str(runner), platform],
                        env={**os.environ, "PATH": f"{tools}:{os.environ['PATH']}",
                             "TMPDIR": str(root), "PROBE_LOG": str(log), "PROBE_EXIT": str(code),
                             "RAWLAB_TRANSFER_MODULE_CACHE": str(external)},
                        capture_output=True, text=True)
                    self.assertEqual(result.returncode, code, result.stdout + result.stderr)
                    calls = log.read_text().splitlines()
                    self.assertEqual(len(set(calls)), 1, "Child suites must reuse the same cache")
                    cache = Path(calls[0])
                    self.assertNotEqual(cache, external)
                    self.assertNotIn(cache, seen, "Separate runs must not reuse a cache")
                    seen.add(cache)
                    self.assertFalse(cache.exists(), "Success and failure must clean up owned cache")
                    self.assertEqual(sentinel.read_text(), "caller-owned")
                    self.assertEqual(list(external.iterdir()), [sentinel])
                    if code:
                        self.assertGreaterEqual(len(calls), 1)
                        self.assertLessEqual(len(calls), 4, "A failing batch must stop remaining suites")
                    else:
                        self.assertGreater(len(calls), 1)
            for platform, code in (("macos", 23), ("ios", 7)):
                with self.subTest(platform=platform, exit=code, jobs="1"):
                    log = root / "calls"
                    log.unlink(missing_ok=True)
                    result = subprocess.run(["/bin/bash", str(runner), platform],
                        env={**os.environ, "PATH": f"{tools}:{os.environ['PATH']}",
                             "TMPDIR": str(root), "PROBE_LOG": str(log), "PROBE_EXIT": str(code),
                             "RAWLAB_APPLE_MODELS_JOBS": "1",
                             "RAWLAB_TRANSFER_MODULE_CACHE": str(external)},
                        capture_output=True, text=True)
                    self.assertEqual(result.returncode, code, result.stdout + result.stderr)
                    calls = log.read_text().splitlines()
                    self.assertEqual(len(calls), 1, "A failing suite must stop later suites under JOBS=1")

    def _skip_probe_root(self):
        directory = tempfile.TemporaryDirectory(prefix="rawlab model skip ")
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        runner = root / "scripts/ci/apple-models.sh"
        runner.parent.mkdir(parents=True)
        shutil.copy2(ROOT / "scripts/ci/apple-models.sh", runner)
        shutil.copy2(ROOT / "scripts/ci/apple_models_scheduler.py", runner.parent)
        tools = root / "bin"
        tools.mkdir()
        for name in ("xcode-select", "xcrun", "python3"):
            tool = tools / name
            tool.write_text(fake_tool_script(name))
            tool.chmod(0o755)
        swift_tool = tools / "swift"
        swift_tool.write_text("#!/bin/bash\nset -eu\nif [[ -n \"${INJECT_FOR:-}\" ]]; then printf 'PASS: simulated swift test\\n'; else printf '%s\\n' \"${INJECT_OUT:-PASS: simulated swift test}\"; fi\n")
        swift_tool.chmod(0o755)
        child = tools / "bash"
        child.write_text('''#!/bin/bash
set -eu
if [[ -n "${INJECT_FOR:-}" && "$1" != *"$INJECT_FOR"* ]]; then
    printf 'PASS: simulated success without skip\\n'
else
    printf '%s\\n' "${INJECT_OUT:-PASS: simulated success without skip}"
fi
exit 0
''')
        child.chmod(0o755)
        return root, runner, tools

    def _run_skip_probe(self, root, runner, tools, platform, injected, only_for=None):
        env = {**os.environ, "PATH": f"{tools}:{os.environ['PATH']}",
               "TMPDIR": str(root), "INJECT_OUT": injected}
        if only_for is not None:
            env["INJECT_FOR"] = only_for
        return subprocess.run(["/bin/bash", str(runner), platform],
            env=env, capture_output=True, text=True)

    def test_logged_skip_fails_both_platform_routes_even_if_child_exited_zero(self):
        root, runner, tools = self._skip_probe_root()
        markers = {"colon-marker": "SKIP: simulated skipped capability",
                   "fixture-marker": "SKIP HDR originals: pass read-only HDR fixture paths"}
        for platform in ("macos", "ios"):
            for name, injected in markers.items():
                with self.subTest(platform=platform, marker=name):
                    result = self._run_skip_probe(root, runner, tools, platform, injected)
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertIn("logged SKIP (forbidden by CI invariant 7)", result.stderr)

    def test_ax_gate_honest_skip_passes_for_the_allowlisted_model_suite(self):
        root, runner, tools = self._skip_probe_root()
        result = self._run_skip_probe(root, runner, tools, "ios", AX_GATE_SKIP_PAIR,
                                      only_for="RawLab/tests/ios-reset-entry-ui.sh")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("::warning::SKIP: accessibility is not trusted here", result.stdout)
        self.assertNotIn("forbidden by CI invariant 7", result.stderr)
        self.assertIn("[model] RawLab/tests/editing/edit-records.sh", result.stdout,
                      "the allowed honest skip must not stop the later suites")

    def test_ax_gate_skip_wording_outside_the_allowlist_still_fails(self):
        root, runner, tools = self._skip_probe_root()
        for platform in ("macos", "ios"):
            with self.subTest(platform=platform):
                result = self._run_skip_probe(root, runner, tools, platform, AX_GATE_SKIP_PAIR)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("logged SKIP (forbidden by CI invariant 7)", result.stderr)

    def test_allowlisted_suite_needs_the_exact_gate_skip_pair(self):
        root, runner, tools = self._skip_probe_root()
        variants = {
            "skip-without-warning": AX_GATE_SKIP_PAIR.splitlines()[0],
            "other-accessibility-wording": "\n".join((
                "SKIP: accessibility is not trusted here; this AX check is skipped",
                "::warning::SKIP: accessibility is not trusted here; this AX check is skipped",
            )),
        }
        for name, injected in variants.items():
            with self.subTest(variant=name):
                result = self._run_skip_probe(root, runner, tools, "ios", injected,
                                              only_for="RawLab/tests/ios-reset-entry-ui.sh")
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("logged SKIP (forbidden by CI invariant 7)", result.stderr)

    def test_allowlisted_suite_still_fails_on_a_smuggled_second_skip(self):
        root, runner, tools = self._skip_probe_root()
        smuggled = AX_GATE_SKIP_PAIR + "\nSKIP: simulated skipped capability"
        result = self._run_skip_probe(root, runner, tools, "ios", smuggled,
                                      only_for="RawLab/tests/ios-reset-entry-ui.sh")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("logged SKIP (forbidden by CI invariant 7)", result.stderr)

    def test_benign_skip_like_output_stays_green(self):
        root, runner, tools = self._skip_probe_root()
        benign = "\n".join((
            "PASS: RAWLAB_SKIP_AX=0 and SKIP_RETURN_CODE=77",
            "PASS: skipped=0 SKIPPED=0 CGImageAlphaInfo.noneSkipLast",
            "/tmp/worktree-SKIP-check/Shared/Localization.swift:12:5: warning: unused value",
            "/U" "sers/SKIP/repo/Shared/HDRSettings.swift:8:1: note: in expansion of macro",
            "PASS: batch export SKIP action preserves active draft",
        ))
        for platform in ("macos", "ios"):
            with self.subTest(platform=platform):
                result = self._run_skip_probe(root, runner, tools, platform, benign)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("PASS: batch export SKIP action preserves active draft", result.stdout)

    def test_apple_models_includes_thumbnail_cache_suite(self):
        script = (ROOT / "scripts/ci/apple-models.sh").read_text(encoding="utf-8")
        self.assertIn("RawLabMac/tests/workspace/thumbnail-cache.sh", script)

    def test_apple_models_includes_usage_termination_suite(self):
        script = (ROOT / "scripts/ci/apple-models.sh").read_text(encoding="utf-8")
        self.assertIn("RawLabMac/tests/workspace/usage-termination.sh", script)

    def test_apple_models_includes_text_fit_suite(self):
        script = (ROOT / "scripts/ci/apple-models.sh").read_text(encoding="utf-8")
        self.assertIn("RawLabMac/tests/ui/text-fit.sh", script)

    def _parallel_probe_root(self):
        directory = tempfile.TemporaryDirectory(prefix="rawlab parallel models ")
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        runner = root / "scripts/ci/apple-models.sh"
        runner.parent.mkdir(parents=True)
        shutil.copy2(ROOT / "scripts/ci/apple-models.sh", runner)
        shutil.copy2(ROOT / "scripts/ci/apple_models_scheduler.py", runner.parent)
        tools = root / "bin"
        tools.mkdir()
        for name in ("xcode-select", "xcrun", "python3"):
            tool = tools / name
            tool.write_text(fake_tool_script(name))
            tool.chmod(0o755)
        swift_tool = tools / "swift"
        swift_tool.write_text("#!/bin/sh\necho 'PASS: simulated swift test'\n")
        swift_tool.chmod(0o755)
        child = tools / "bash"
        child.write_text('''#!/bin/bash
set -eu
suite="$1"
printf '%s|%s|%s\n' "$suite" "$TMPDIR" "$RAWLAB_TEST_TMP_DIR" >> "$PROBE_RECORDS"
active_dir="$PROBE_ACTIVE/$(basename "$suite").$$"
mkdir -p "$active_dir"
sleep 0.12
count="$(ls -1 "$PROBE_ACTIVE" | wc -l | tr -d ' ')"
printf '%s\n' "$count" >> "$PROBE_COUNTS"
rmdir "$active_dir"
if [[ -n "${SKIP_SUITES:-}" ]] && [[ ",${SKIP_SUITES}," == *",${suite},"* ]]; then
    printf '%s\n' "${SKIP_PAYLOAD:-SKIP: simulated concurrent skip}"
    exit 0
fi
for entry in ${FAIL_SUITES:-}; do
    if [[ "${entry%%=*}" == "$suite" ]]; then
        printf 'FAIL: %s simulated failure\n' "$suite"
        exit "${entry##*=}"
    fi
done
printf 'PASS: %s line 1\n' "$suite"
sleep 0.02
printf 'PASS: %s line 2\n' "$suite"
''')
        child.chmod(0o755)
        return root, runner, tools

    def test_parallel_suites_isolate_logs_and_tmpdirs_and_respect_concurrency_cap(self):
        root, runner, tools = self._parallel_probe_root()
        for jobs, min_c, max_c in ((None, 2, 4), ("1", 1, 1)):
            with self.subTest(jobs=jobs):
                records = root / f"records-{jobs or 'default'}"
                counts = root / f"counts-{jobs or 'default'}"
                active = root / f"active-{jobs or 'default'}"
                active.mkdir()
                env = {
                    **os.environ,
                    "PATH": f"{tools}:{os.environ['PATH']}",
                    "TMPDIR": f"{root}/",
                    "PROBE_RECORDS": str(records),
                    "PROBE_COUNTS": str(counts),
                    "PROBE_ACTIVE": str(active),
                }
                if jobs is not None:
                    env["RAWLAB_APPLE_MODELS_JOBS"] = jobs
                else:
                    env.pop("RAWLAB_APPLE_MODELS_JOBS", None)
                result = subprocess.run(["/bin/bash", str(runner), "ios"], env=env, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                lines = records.read_text().splitlines()
                self.assertEqual(len(lines), 23)
                tmpdirs = [line.split("|")[1] for line in lines]
                rawlab_tmps = [line.split("|")[2] for line in lines]
                self.assertEqual(len(set(tmpdirs)), len(lines), "Each suite must get an isolated TMPDIR")
                self.assertEqual(tmpdirs, rawlab_tmps)
                for td in tmpdirs:
                    self.assertNotIn("//", td, f"Suite TMPDIR must normalize trailing slash: {td}")
                    self.assertFalse(Path(td).exists(), f"Suite temp dir not cleaned: {td}")
                observed_max = max(int(c) for c in counts.read_text().splitlines())
                self.assertGreaterEqual(observed_max, min_c)
                self.assertLessEqual(observed_max, max_c)
                out_lines = [l for l in result.stdout.splitlines() if l.startswith(("[model] ", "PASS: "))]
                model_headers = [i for i, l in enumerate(out_lines) if l.startswith("[model] ")]
                self.assertEqual(len(model_headers), len(lines))
                for idx in model_headers:
                    suite_name = out_lines[idx].split(" ", 1)[1]
                    self.assertEqual(out_lines[idx + 1], f"PASS: {suite_name} line 1")
                    self.assertEqual(out_lines[idx + 2], f"PASS: {suite_name} line 2")

    def test_parallel_logged_skip_in_any_concurrent_worker_fails_without_swallowing(self):
        root, runner, tools = self._parallel_probe_root()
        records = root / "records"
        counts = root / "counts"
        active = root / "active"
        active.mkdir()
        result = subprocess.run(
            ["/bin/bash", str(runner), "macos"],
            env={
                **os.environ,
                "PATH": f"{tools}:{os.environ['PATH']}",
                "TMPDIR": str(root),
                "PROBE_RECORDS": str(records),
                "PROBE_COUNTS": str(counts),
                "PROBE_ACTIVE": str(active),
                "SKIP_SUITES": "Shared/tests/hdr-source-probe.sh",
                "SKIP_PAYLOAD": "SKIP: simulated concurrent skip",
            },
            capture_output=True,
            text=True,
        )
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("error: Shared/tests/hdr-source-probe.sh logged SKIP (forbidden by CI invariant 7)", result.stderr)

    def _run_parallel_probe(self, root, runner, tools, platform, tag, **extra):
        active = root / f"active-{tag}"
        active.mkdir()
        env = {
            **os.environ,
            "PATH": f"{tools}:{os.environ['PATH']}",
            "TMPDIR": str(root),
            "PROBE_RECORDS": str(root / f"records-{tag}"),
            "PROBE_COUNTS": str(root / f"counts-{tag}"),
            "PROBE_ACTIVE": str(active),
            **extra,
        }
        return subprocess.run(["/bin/bash", str(runner), platform], env=env, capture_output=True, text=True)

    def test_parallel_failures_name_every_failed_suite_and_exit_code_on_stderr(self):
        root, runner, tools = self._parallel_probe_root()
        result = self._run_parallel_probe(
            root, runner, tools, "macos", "concurrent",
            FAIL_SUITES="Shared/tests/hdr-native-request.sh=23 Shared/tests/hdr-source-probe.sh=5")
        self.assertIn(result.returncode, (23, 5), result.stdout + result.stderr)
        self.assertIn("error: Shared/tests/hdr-native-request.sh failed with exit code 23", result.stderr)
        self.assertIn("error: Shared/tests/hdr-source-probe.sh failed with exit code 5", result.stderr)
        self.assertIn("error: apple models (macos): 2 failure(s)", result.stderr)
        self.assertIn("error:   Shared/tests/hdr-native-request.sh (exit 23)", result.stderr)
        self.assertIn("error:   Shared/tests/hdr-source-probe.sh (exit 5)", result.stderr)
        self.assertNotIn("FAIL: ", result.stderr, "suite output stays in the replayed stdout log")
        self.assertIn("error:   ", result.stderr)

    def test_serial_failure_and_logged_skip_are_summarized_with_exit_codes(self):
        root, runner, tools = self._parallel_probe_root()
        with self.subTest(case="jobs=1 failure"):
            result = self._run_parallel_probe(
                root, runner, tools, "ios", "serial", RAWLAB_APPLE_MODELS_JOBS="1",
                FAIL_SUITES="Shared/tests/color-grading-interaction.sh=42")
            self.assertEqual(result.returncode, 42, result.stdout + result.stderr)
            self.assertIn("error: Shared/tests/color-grading-interaction.sh failed with exit code 42", result.stderr)
            self.assertIn("error: apple models (ios): 1 failure(s)", result.stderr)
            self.assertIn("error:   Shared/tests/color-grading-interaction.sh (exit 42)", result.stderr)
            self.assertRegex(result.stderr, r"error:   \d+ queued suite\(s\) were not started after the first failure")
            self.assertNotIn("[model] RawLab/tests/hdr/hdr-canvas.sh", result.stdout,
                             "later suites must not start after a serial failure")
        with self.subTest(case="logged skip"):
            result = self._run_parallel_probe(
                root, runner, tools, "ios", "skip", RAWLAB_APPLE_MODELS_JOBS="1",
                SKIP_SUITES="Shared/tests/color-grading-interaction.sh")
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("error:   Shared/tests/color-grading-interaction.sh (logged SKIP)", result.stderr)
        with self.subTest(case="all green"):
            result = self._run_parallel_probe(root, runner, tools, "ios", "green")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertNotIn("failed", result.stderr)

    def test_parallel_ax_honest_skip_allows_only_allowlisted_suite_while_concurrent_skip_elsewhere_fails(self):
        root, runner, tools = self._parallel_probe_root()
        for idx, (skip_suites, expected_rc) in enumerate((
            ("RawLab/tests/ios-reset-entry-ui.sh", 0),
            ("RawLab/tests/ios-reset-entry-ui.sh,Shared/tests/color-grading-interaction.sh", 1),
        )):
            with self.subTest(skip_suites=skip_suites):
                active = root / f"active-{idx}"
                active.mkdir()
                result = subprocess.run(
                    ["/bin/bash", str(runner), "ios"],
                    env={
                        **os.environ,
                        "PATH": f"{tools}:{os.environ['PATH']}",
                        "TMPDIR": str(root),
                        "PROBE_RECORDS": str(root / f"records-{idx}"),
                        "PROBE_COUNTS": str(root / f"counts-{idx}"),
                        "PROBE_ACTIVE": str(active),
                        "SKIP_SUITES": skip_suites,
                        "SKIP_PAYLOAD": AX_GATE_SKIP_PAIR,
                    },
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(result.returncode, expected_rc, result.stdout + result.stderr)
                if expected_rc == 0:
                    self.assertIn("::warning::SKIP: accessibility is not trusted here", result.stdout)
                else:
                    self.assertIn("error: Shared/tests/color-grading-interaction.sh logged SKIP (forbidden by CI invariant 7)", result.stderr)

    def test_high_concurrency_replay_survives_signals_and_nonblocking_stdout_on_a_full_pipe(self):
        root, runner, tools = self._parallel_probe_root()
        child = tools / "bash"
        child.write_text('''#!/bin/bash
set -eu
suite="$1"
sleep "$(( RANDOM % 3 )).$(( RANDOM % 10 ))"
for i in $(seq 1 200); do printf 'PASS: %s line %04d %s\\n' "$suite" "$i" "$(printf '%060d' 0)"; done
''')
        child.chmod(0o755)
        for attempt, nonblocking in ((0, False), (1, False), (2, True)):
            with self.subTest(attempt=attempt, nonblocking_stdout=nonblocking):
                read_fd, write_fd = os.pipe()
                if nonblocking:
                    os.set_blocking(write_fd, False)
                process = subprocess.Popen(["/bin/bash", str(runner), "ios"], stdout=write_fd, stderr=subprocess.PIPE,
                    env={**os.environ, "PATH": f"{tools}:{os.environ['PATH']}", "TMPDIR": str(root),
                         "RAWLAB_APPLE_MODELS_JOBS": "8"}, start_new_session=True)
                os.close(write_fd)
                errors = []
                reader = threading.Thread(target=lambda: errors.append(process.stderr.read()))
                reader.start()
                done = threading.Event()
                def flood():
                    while not done.wait(0.001):
                        try:
                            os.killpg(process.pid, signal.SIGCHLD)
                        except OSError:  # gone, or EPERM from macOS once the group starts exiting
                            return
                flooder = threading.Thread(target=flood)
                flooder.start()
                chunks = []
                while True:
                    chunk = os.read(read_fd, 512)
                    if not chunk:
                        break
                    chunks.append(chunk)
                    time.sleep(0.005)
                os.close(read_fd)
                process.wait(timeout=300)
                done.set()
                flooder.join(timeout=10)
                reader.join(timeout=60)
                process.stderr.close()
                stdout = b"".join(chunks).decode()
                stderr = errors[0].decode() if errors else ""
                self.assertNotIn("write error", stdout + stderr)
                self.assertEqual(process.returncode, 0, stderr[-2000:])
                lines = stdout.splitlines()
                headers = [i for i, line in enumerate(lines) if line.startswith("[model] ")]
                self.assertEqual(len(headers), 23)
                for index in headers:
                    suite = lines[index].split(" ", 1)[1]
                    body = lines[index + 1:index + 201]
                    self.assertEqual(len(body), 200)
                    self.assertTrue(all(line.startswith(f"PASS: {suite} line ") for line in body),
                                    f"replayed log of {suite} is interleaved or truncated")

    def test_swiftpm_waiter_sigterm_does_not_steal_active_lock_or_build_concurrently(self):
        helper = ROOT / "scripts/ci/swiftpm-rawlabkit.sh"
        for fn_call in (
            'rawlabkit_flags link "$SCRATCH" macos 0',
            'rawlabnative_flags link "$SCRATCH" macos 0 all',
        ):
            with self.subTest(fn_call=fn_call):
                with tempfile.TemporaryDirectory(prefix="rawlab swiftpm lock ") as directory:
                    root = Path(directory)
                    tools = root / "bin"
                    tools.mkdir()
                    sdk = root / "MacOSX.sdk"
                    sdk.mkdir()
                    scratch = root / "scratch"
                    bin_dir = root / "bin_out"
                    bin_dir.mkdir()
                    for mod in ("RawLabKit", "RawLabNativeTypes", "RawLabNative"):
                        (bin_dir / f"{mod}.swiftmodule").write_text("mod")
                        (bin_dir / f"lib{mod}.a").write_text("lib")

                    swift_log = root / "swift_events.log"
                    swift_tool = tools / "swift"
                    swift_tool.write_text('''#!/bin/bash
set -eu
if [[ "$*" == *"--show-bin-path"* ]]; then
    printf '%s\\n' "$FAKE_BIN_DIR"
    exit 0
fi
printf 'START:%s\\n' "$CALLER_ID" >> "$SWIFT_LOG"
sleep 1.0
printf 'END:%s\\n' "$CALLER_ID" >> "$SWIFT_LOG"
''')
                    swift_tool.chmod(0o755)
                    xcrun_tool = tools / "xcrun"
                    xcrun_tool.write_text(f"#!/bin/sh\necho '{sdk}'\n")
                    xcrun_tool.chmod(0o755)

                    cmd_tpl = (
                        f'export ROOT="{ROOT}" SDK="{sdk}" SCRATCH="{scratch}"; '
                        f'source "{helper}" && {fn_call}'
                    )
                    base_env = {
                        k: v for k, v in os.environ.items()
                        if k not in ("RAWLAB_SWIFTPM_CACHE", "RAWLAB_SWIFTPM_PREBUILT", "RAWLAB_SWIFTPM_PREBUILT_MACOS")
                    }
                    base_env.update({
                        "PATH": f"{tools}:{os.environ['PATH']}",
                        "FAKE_BIN_DIR": str(bin_dir),
                        "SWIFT_LOG": str(swift_log),
                        "RAWLAB_ARCH": "arm64",
                    })
                    holder = subprocess.Popen(
                        ["/bin/bash", "-c", cmd_tpl],
                        env={**base_env, "CALLER_ID": "A"},
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        text=True,
                    )
                    waiter = None
                    try:
                        lock_dir = scratch / "macos-arm64-MacOSX.lock"
                        deadline = time.monotonic() + 5.0
                        while time.monotonic() < deadline:
                            if lock_dir.is_dir() and swift_log.exists() and "START:A" in swift_log.read_text():
                                break
                            time.sleep(0.02)
                        self.assertTrue(lock_dir.is_dir(), "Holder A never acquired lock_dir")

                        waiter = subprocess.Popen(
                            ["/bin/bash", "-c", cmd_tpl],
                            env={**base_env, "CALLER_ID": "B"},
                            stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE,
                            text=True,
                            start_new_session=True,
                        )
                        time.sleep(0.25)
                        self.assertIsNone(waiter.poll(), "Waiter B should still be waiting on A's lock")
                        os.killpg(waiter.pid, signal.SIGTERM)
                        waiter_out, waiter_err = waiter.communicate(timeout=5)
                        self.assertNotEqual(waiter.returncode, 0, waiter_out + waiter_err)
                        self.assertTrue(lock_dir.is_dir(), "Interrupted waiter B must NOT remove holder A's lock_dir")

                        holder_out, holder_err = holder.communicate(timeout=5)
                        self.assertEqual(holder.returncode, 0, holder_out + holder_err)
                        self.assertFalse(lock_dir.exists(), "Holder A must release lock_dir after finishing")
                        events = swift_log.read_text().splitlines()
                        self.assertEqual(events, ["START:A", "END:A"], f"Waiter B must not run concurrent swift build: {events}")
                    finally:
                        for proc in (waiter, holder):
                            if proc is not None and proc.poll() is None:
                                proc.kill()
                            if proc is not None:
                                proc.communicate()

    def test_swiftpm_stale_lock_from_dead_pid_is_reclaimed_without_hanging(self):
        helper = ROOT / "scripts/ci/swiftpm-rawlabkit.sh"
        dead = subprocess.Popen(["/bin/sh", "-c", "true"])
        dead.wait(timeout=5)
        dead_pid = dead.pid
        for fn_call in (
            'rawlabkit_flags link "$SCRATCH" macos 0',
            'rawlabnative_flags link "$SCRATCH" macos 0 all',
        ):
            with self.subTest(fn_call=fn_call), tempfile.TemporaryDirectory(prefix="rawlab swiftpm stale ") as directory:
                root = Path(directory)
                tools = root / "bin"
                tools.mkdir()
                sdk = root / "MacOSX.sdk"
                sdk.mkdir()
                scratch = root / "scratch"
                bin_dir = root / "bin_out"
                bin_dir.mkdir()
                for mod in ("RawLabKit", "RawLabNativeTypes", "RawLabNative"):
                    (bin_dir / f"{mod}.swiftmodule").write_text("mod")
                    (bin_dir / f"lib{mod}.a").write_text("lib")
                (tools / "swift").write_text(
                    '#!/bin/bash\nif [[ "$*" == *"--show-bin-path"* ]]; then printf "%s\\n" "$FAKE_BIN_DIR"; fi\n'
                )
                (tools / "swift").chmod(0o755)
                (tools / "xcrun").write_text(f"#!/bin/sh\necho '{sdk}'\n")
                (tools / "xcrun").chmod(0o755)

                lock_dir = scratch / "macos-arm64-MacOSX.lock"
                lock_dir.mkdir(parents=True)
                (lock_dir / "pid").write_text(f"{dead_pid}\n")

                base_env = {
                    k: v for k, v in os.environ.items()
                    if k not in ("RAWLAB_SWIFTPM_CACHE", "RAWLAB_SWIFTPM_PREBUILT", "RAWLAB_SWIFTPM_PREBUILT_MACOS")
                }
                base_env.update({
                    "PATH": f"{tools}:{os.environ['PATH']}",
                    "FAKE_BIN_DIR": str(bin_dir),
                    "RAWLAB_ARCH": "arm64",
                })
                res = subprocess.run(
                    ["/bin/bash", "-euo", "pipefail", "-c",
                     f'export ROOT="{ROOT}" SDK="{sdk}" SCRATCH="{scratch}"; source "{helper}" && {fn_call}'],
                    env=base_env, capture_output=True, text=True, timeout=10,
                )
                self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                self.assertFalse(lock_dir.exists(), "Stale lock must be reclaimed and cleaned up")

    def test_swiftpm_concurrent_stale_reclaim_serializes_builds_and_isolates_deployment_targets(self):
        helper = ROOT / "scripts/ci/swiftpm-rawlabkit.sh"
        dead = subprocess.Popen(["/bin/sh", "-c", "true"])
        dead.wait(timeout=5)
        with tempfile.TemporaryDirectory(prefix="rawlab swiftpm race ") as directory:
            root = Path(directory)
            tools = root / "bin"
            tools.mkdir()
            sdk = root / "MacOSX.sdk"
            sdk.mkdir()
            scratch = root / "scratch"
            bin_dir = root / "bin_out"
            bin_dir.mkdir()
            for mod in ("RawLabKit", "RawLabNativeTypes", "RawLabNative"):
                (bin_dir / f"{mod}.swiftmodule").write_text("mod")
                (bin_dir / f"lib{mod}.a").write_text("lib")
            swift_log = root / "swift.log"
            (tools / "swift").write_text(
                '#!/bin/bash\nset -eu\n'
                'if [[ "$*" == *"--show-bin-path"* ]]; then printf "%s\\n" "$FAKE_BIN_DIR"; exit 0; fi\n'
                'printf "START:%s:%s\\n" "$CALLER_ID" "$*" >> "$SWIFT_LOG"\n'
                'sleep 0.35\n'
                'printf "END:%s\\n" "$CALLER_ID" >> "$SWIFT_LOG"\n'
            )
            (tools / "swift").chmod(0o755)
            (tools / "xcrun").write_text(f"#!/bin/sh\necho '{sdk}'\n")
            (tools / "xcrun").chmod(0o755)

            lock_dir = scratch / "macos-arm64-MacOSX.lock"
            lock_dir.mkdir(parents=True)
            (lock_dir / "pid").write_text(f"{dead.pid}\n")

            base_env = {
                k: v for k, v in os.environ.items()
                if k not in ("RAWLAB_SWIFTPM_CACHE", "RAWLAB_SWIFTPM_PREBUILT", "RAWLAB_SWIFTPM_PREBUILT_MACOS",
                             "MACOSX_DEPLOYMENT_TARGET")
            }
            base_env.update({
                "PATH": f"{tools}:{os.environ['PATH']}",
                "FAKE_BIN_DIR": str(bin_dir),
                "SWIFT_LOG": str(swift_log),
                "RAWLAB_ARCH": "arm64",
            })
            cmd = f'export ROOT="{ROOT}" SDK="{sdk}" SCRATCH="{scratch}"; source "{helper}" && rawlabkit_flags link "$SCRATCH" macos 0'
            p1 = subprocess.Popen(["/bin/bash", "-euo", "pipefail", "-c", cmd],
                                  env={**base_env, "CALLER_ID": "B"}, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            p2 = subprocess.Popen(["/bin/bash", "-euo", "pipefail", "-c", cmd],
                                  env={**base_env, "CALLER_ID": "C"}, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            o1, e1 = p1.communicate(timeout=15)
            o2, e2 = p2.communicate(timeout=15)
            self.assertEqual(p1.returncode, 0, o1 + e1)
            self.assertEqual(p2.returncode, 0, o2 + e2)
            self.assertFalse(lock_dir.exists())
            events = [line.split(":")[0] + ":" + line.split(":")[1] for line in swift_log.read_text().splitlines()]
            self.assertEqual(len(events), 4, events)
            self.assertEqual(events[0].split(":")[0], "START")
            self.assertEqual(events[1], "END:" + events[0].split(":")[1], f"Concurrent build overlapped: {events}")
            self.assertEqual(events[2].split(":")[0], "START")
            self.assertEqual(events[3], "END:" + events[2].split(":")[1], f"Concurrent build overlapped: {events}")

            # Non-default deployment target must use a separate scratch directory.
            res15 = subprocess.run(
                ["/bin/bash", "-euo", "pipefail", "-c",
                 f'export ROOT="{ROOT}" SDK="{sdk}" SCRATCH="{scratch}"; source "{helper}"; '
                 'printf "%s\\n%s\\n" '
                 '"$(_rawlab_swiftpm_scratch_dir "$SCRATCH" macos arm64 "$SDK" 14.0 0)" '
                 '"$(_rawlab_swiftpm_scratch_dir "$SCRATCH" macos arm64 "$SDK" 15.0 0)"'],
                env=base_env, capture_output=True, text=True, check=True,
            )
            d14, d15 = res15.stdout.splitlines()
            self.assertNotEqual(d14, d15)
            self.assertTrue(d14.endswith("/macos-arm64-MacOSX"))
            self.assertTrue(d15.endswith("/macos-arm64-MacOSX-t15.0"))

    def test_sigterm_terminates_child_suites_without_post_exit_sentinels(self):
        with tempfile.TemporaryDirectory(prefix="rawlab sigterm tree ") as directory:
            root = Path(directory)
            runner = root / "scripts/ci/apple-models.sh"
            runner.parent.mkdir(parents=True)
            shutil.copy2(ROOT / "scripts/ci/apple-models.sh", runner)
            shutil.copy2(ROOT / "scripts/ci/apple_models_scheduler.py", runner.parent)
            tools = root / "bin"
            tools.mkdir()
            for name in ("xcode-select", "xcrun", "python3"):
                tool = tools / name
                tool.write_text(fake_tool_script(name))
                tool.chmod(0o755)
            swift_tool = tools / "swift"
            swift_tool.write_text("#!/bin/sh\necho 'PASS: simulated swift test'\n")
            swift_tool.chmod(0o755)

            started_dir = root / "started"
            sentinel_dir = root / "sentinels"
            started_dir.mkdir()
            sentinel_dir.mkdir()
            child = tools / "bash"
            child.write_text('''#!/bin/bash
suite_name="$(basename "$1" .sh)"
: > "$PROBE_STARTED/$suite_name"
/bin/sleep 1.2
: > "$PROBE_SENTINELS/$suite_name"
''')
            child.chmod(0o755)

            proc = subprocess.Popen(
                ["/bin/bash", str(runner), "macos"],
                env={
                    **os.environ,
                    "PATH": f"{tools}:{os.environ['PATH']}",
                    "TMPDIR": str(root),
                    "PROBE_STARTED": str(started_dir),
                    "PROBE_SENTINELS": str(sentinel_dir),
                },
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                deadline = time.monotonic() + 10.0
                while time.monotonic() < deadline:
                    if len(list(started_dir.iterdir())) >= 4:
                        break
                    time.sleep(0.02)
                self.assertGreaterEqual(len(list(started_dir.iterdir())), 4, "Expected 4 concurrent suites to start")

                proc.send_signal(signal.SIGTERM)
                proc.communicate(timeout=5)
                self.assertNotEqual(proc.returncode, 0)
            finally:
                if proc.poll() is None:
                    proc.kill()
                proc.communicate()
            time.sleep(1.5)
            self.assertEqual(
                [p.name for p in sentinel_dir.iterdir()],
                [],
                "SIGTERM must terminate descendant suite processes without post-exit sentinels",
            )

    def test_multi_trailing_slash_tmpdir_and_relative_swiftpm_cache_resolve_cleanly(self):
        root, runner, tools = self._parallel_probe_root()
        tmp_base = root / "probe_slash"
        tmp_base.mkdir()
        records = root / "records"
        counts = root / "counts"
        active = root / "active"
        active.mkdir()
        swift_log = root / "swift_calls.log"
        tools_swift = tools / "swift"
        tools_swift.write_text('''#!/bin/bash
printf '%s\\n' "$*" >> "$SWIFT_LOG"
echo 'PASS: simulated swift test'
''')
        tools_swift.chmod(0o755)
        child = tools / "bash"
        child.write_text('''#!/bin/bash
set -eu
suite="$1"
printf '%s|%s|%s|%s\\n' "$suite" "$TMPDIR" "$RAWLAB_TEST_TMP_DIR" "$RAWLAB_SWIFTPM_CACHE" >> "$PROBE_RECORDS"
printf 'PASS: %s\\n' "$suite"
''')
        child.chmod(0o755)

        result = subprocess.run(
            ["/bin/bash", str(runner), "macos"],
            env={
                **os.environ,
                "PATH": f"{tools}:{os.environ['PATH']}",
                "TMPDIR": f"{tmp_base}///",
                "RAWLAB_CI_SWIFTPM_CACHE": ".cache/rel-swiftpm",
                "PROBE_RECORDS": str(records),
                "PROBE_COUNTS": str(counts),
                "PROBE_ACTIVE": str(active),
                "SWIFT_LOG": str(swift_log),
            },
            capture_output=True,
            text=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        lines = records.read_text().splitlines()
        self.assertGreater(len(lines), 1)
        expected_cache = str(root / ".cache/rel-swiftpm/deps")
        for line in lines:
            _, suite_tmp, rawlab_tmp, cache_dir = line.split("|")
            self.assertNotIn("//", suite_tmp)
            self.assertNotIn("//", rawlab_tmp)
            self.assertEqual(suite_tmp, rawlab_tmp)
            self.assertEqual(cache_dir, expected_cache)
        self.assertTrue((root / ".cache/rel-swiftpm/deps").is_dir())
        self.assertTrue((root / ".cache/rel-swiftpm/tests").is_dir())
        self.assertIn(f"--scratch-path {root / '.cache/rel-swiftpm/tests'}", swift_log.read_text())

    def test_macos_release_swift_test_uses_isolated_scratch_and_rejects_skip_or_empty_runs(self):
        root, runner, tools = self._parallel_probe_root()
        swift_log = root / "swift_release_calls.log"
        tools_swift = tools / "swift"
        tools_swift.write_text('''#!/bin/bash
printf '%s\\n' "$*" >> "$SWIFT_LOG"
if [[ "$*" == *"-c release"* ]]; then
    if [[ "${RELEASE_EMPTY_OUT:-0}" == "1" ]]; then
        exit 0
    fi
    printf '%s\\n' "${RELEASE_OUT:-Executed 141 tests, with 0 failures (0 unexpected) in 6.500 (6.500) seconds}"
else
    printf 'Executed 141 tests, with 0 failures (0 unexpected) in 20.000 (20.000) seconds\\n'
fi
''')
        tools_swift.chmod(0o755)
        child = tools / "bash"
        child.write_text('#!/bin/bash\nprintf "PASS: %s\\n" "$1"\n')
        child.chmod(0o755)

        def run_case(platform, tag, **extra):
            swift_log.unlink(missing_ok=True)
            return self._run_parallel_probe(
                root, runner, tools, platform, tag,
                RAWLAB_CI_SWIFTPM_CACHE=f".cache/rel-{tag}",
                SWIFT_LOG=str(swift_log),
                **extra,
            )

        mac_ok = run_case("macos", "release-ok")
        self.assertEqual(mac_ok.returncode, 0, mac_ok.stdout + mac_ok.stderr)
        calls = swift_log.read_text().splitlines()
        self.assertEqual(len(calls), 2, f"macOS route must invoke Debug and Release swift test: {calls}")
        self.assertIn(f"--scratch-path {root / '.cache/rel-release-ok/tests'}", calls[0])
        self.assertNotIn("-c release", calls[0])
        self.assertIn("-c release", calls[1])
        self.assertIn("-Xswiftc -enable-testing", calls[1])
        self.assertIn(f"--scratch-path {root / '.cache/rel-release-ok/tests-release'}", calls[1])
        self.assertTrue((root / ".cache/rel-release-ok/tests-release").is_dir())

        ios_ok = run_case("ios", "ios-no-release")
        self.assertEqual(ios_ok.returncode, 0, ios_ok.stdout + ios_ok.stderr)
        ios_calls = swift_log.read_text().splitlines()
        self.assertEqual(len(ios_calls), 1, f"iOS route must keep only Debug swift test: {ios_calls}")
        self.assertNotIn("-c release", ios_calls[0])
        self.assertFalse((root / ".cache/rel-ios-no-release/tests-release").exists())

        skip_res = run_case("macos", "release-skip", RELEASE_OUT="SKIP: simulated release skip")
        self.assertEqual(skip_res.returncode, 1, skip_res.stdout + skip_res.stderr)
        self.assertIn("swift test (release) logged SKIP (forbidden by CI invariant 7)", skip_res.stderr)

        empty_cases = (
            ("zero-xctest", {"RELEASE_OUT": "Executed 0 tests, with 0 failures (0 unexpected) in 0.000 (0.001) seconds"}),
            ("no-matching", {"RELEASE_OUT": "warning: No matching test cases were run"}),
            ("zero-swift-testing", {"RELEASE_OUT": "Test run with 0 tests in 0 suites passed after 0.001 seconds."}),
            ("empty-stdout", {"RELEASE_EMPTY_OUT": "1"}),
        )
        for name, extra in empty_cases:
            with self.subTest(empty_case=name):
                res = run_case("macos", f"empty-{name}", **extra)
                self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
                self.assertIn("swift test (release) executed 0 tests", res.stderr)

    def test_swift_test_rejects_xctest_and_swift_testing_skips(self):
        root, runner, tools = self._parallel_probe_root()
        (tools / "swift").write_text('''#!/bin/bash
if [[ "$*" == *"-c release"* ]]; then printf '%s\\n' "${SWIFT_RELEASE_OUT:-$SWIFT_OUT}"; else printf '%s\\n' "$SWIFT_OUT"; fi
''')
        (tools / "swift").chmod(0o755)
        child = tools / "bash"
        child.write_text('#!/bin/bash\nprintf "PASS: %s\\n" "$1"\n')
        child.chmod(0o755)
        executed = "\t Executed 2 tests, with {} and 0 failures (0 unexpected) in 0.001 (0.002) seconds"
        cases = (
            ("xctskip", executed.format("1 test skipped"), 1),
            ("xctskip-plural", executed.format("12 tests skipped"), 1),
            ("swift-testing-disabled",
             executed.replace("with {} and ", "with ") + '\n\u279c Test disabledCase() skipped: "off"', 1),
            ("none-skipped", executed.format("0 tests skipped") + "\nTest Case '-[T testSkippedFieldsSurvive]' passed (0.000 seconds)."
             "\ndiagnostic: with 1 test skipped in the fixture", 0),
        )
        for name, output, expected in cases:
            for platform in ("macos", "ios"):
                with self.subTest(case=name, platform=platform):
                    res = self._run_parallel_probe(
                        root, runner, tools, platform, f"skip-{name}-{platform}",
                        RAWLAB_CI_SWIFTPM_CACHE=f".cache/skip-{name}-{platform}", SWIFT_OUT=output,
                    )
                    self.assertEqual(res.returncode, expected, res.stdout + res.stderr)
                    if expected:
                        self.assertIn("swift test reported skipped tests (forbidden by CI invariant 7)", res.stderr)
        release_only = self._run_parallel_probe(
            root, runner, tools, "macos", "skip-release-only",
            RAWLAB_CI_SWIFTPM_CACHE=".cache/skip-release-only",
            SWIFT_OUT=executed.replace("with {} and ", "with "),
            SWIFT_RELEASE_OUT=executed.format("1 test skipped"),
        )
        self.assertEqual(release_only.returncode, 1, release_only.stdout + release_only.stderr)
        self.assertIn("swift test (release) reported skipped tests", release_only.stderr)


if __name__ == "__main__":
    unittest.main()
