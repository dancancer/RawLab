"""Environment, binary, fixture, and shared-sample path resolution for E2E tests."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import platform
import subprocess
import sys


def canonical_mac_path(path: Path) -> Path:
    """Resolve symlinks and strip macOS `/private` prefix on `/var`, `/tmp`, `/etc`.

    Matches `lutools/src/platform/file_lock.cpp` (`readMacFileIdentity`) and
    Apple Foundation `URL.standardizedFileURL.path`.
    """
    resolved = path.resolve()
    if sys.platform == "darwin":
        text = str(resolved)
        for prefix in ("/private/tmp", "/private/var", "/private/etc"):
            if text == prefix or text.startswith(prefix + "/"):
                return Path(text[len("/private"):])
    return resolved


def resolve_repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def resolve_build_repo_root(
    target: "E2EConfig | Path",
    fallback_repo_root: Path | None = None,
) -> Path:
    """Derive the repository root owning `build_dir` when it lives in an external worktree."""
    if isinstance(target, E2EConfig):
        build_dir = target.build_dir
        fallback = target.repo_root if fallback_repo_root is None else fallback_repo_root
    else:
        build_dir = target
        fallback = resolve_repo_root() if fallback_repo_root is None else fallback_repo_root
    resolved = canonical_mac_path(build_dir)
    for cand in (resolved, *resolved.parents):
        if (cand / "lutools").is_dir() and (
            (cand / "RawLabMac/tests/lib/compile.sh").is_file()
            or (cand / "RawLabMac").is_dir()
        ):
            return cand
    return fallback


def resolve_common_root(repo_root: Path) -> Path:
    override = os.environ.get("RAWLAB_E2E_COMMON_ROOT", "").strip()
    if override:
        return canonical_mac_path(Path(override).expanduser())
    try:
        res = subprocess.run(
            ["git", "-C", str(repo_root), "rev-parse", "--path-format=absolute", "--git-common-dir"],
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode == 0 and res.stdout.strip():
            common_git = Path(res.stdout.strip())
            if common_git.name == ".git":
                return canonical_mac_path(common_git.parent)
            return canonical_mac_path(common_git)
    except OSError:
        pass
    return repo_root


@dataclass(frozen=True)
class E2EConfig:
    repo_root: Path
    common_root: Path
    build_dir: Path
    cli_bin: Path
    shared_cache_dir: Path
    cache_raw_dir: Path
    cache_raw_reference_dir: Path
    cache_proraw_hdr_dir: Path
    cache_ai_models_dir: Path
    cache_hdr_codecs_dir: Path
    cache_hdr_photos_dir: Path
    fixtures_dir: Path
    shared_fixtures_dir: Path
    specs_dir: Path
    lens_db_dir: Path
    bundled_looks_dir: Path
    flog2_luts_dir: Path
    tmp_root: Path
    bin_dir: Path
    reports_dir: Path
    work_dir: Path

    @property
    def effective_repo_root(self) -> Path:
        return resolve_build_repo_root(self.build_dir, self.repo_root)

    @property
    def is_windows(self) -> bool:
        return platform.system() == "Windows"

    @property
    def is_macos(self) -> bool:
        return platform.system() == "Darwin"

    def ensure_runtime_dirs(self) -> None:
        self.tmp_root.mkdir(parents=True, exist_ok=True)
        self.bin_dir.mkdir(parents=True, exist_ok=True)
        self.reports_dir.mkdir(parents=True, exist_ok=True)
        self.work_dir.mkdir(parents=True, exist_ok=True)

    # ---- Canonical sample & asset resolvers ----

    def sample_dsc06251_arw(self) -> Path:
        local = self.repo_root / "lutools/examples/DSC06251.ARW"
        if local.is_file():
            return local
        return self.cache_raw_dir / "dc280884db9e0d2e1e7389dca1370958ea8fde749cef8169702f64237d98763f.arw"

    def sample_dji_dng(self) -> Path:
        return self.repo_root / "lutools/examples/DJI_20250602164503_0444_D.DNG"

    def sample_73mp_arw(self) -> Path:
        return self.cache_raw_dir / "6bc9a7bfcf6f2a1d2ddcd7f4ef298536bc58a3bb40e2317fe771e18938bc9517.arw"

    def sample_46mp_nef(self) -> Path:
        return self.cache_raw_dir / "88cd0b5f2294087a75d68bde153438ff6c569d034fa872fd11cace2dcbba30df.nef"

    def sample_cr3(self) -> Path:
        return self.cache_raw_dir / "f1df4ca5f4c38d0d4d98a4d90cd467a0b22f0b42719a3cc67788d66954b63f73.cr3"

    def sample_xtrans_raf(self) -> Path:
        return self.cache_raw_dir / "4c2ece48dce581363e1b36cba0ab125e27a36b71a35b0f6645ace48473c5f027.raf"

    def sample_60mp_dng(self) -> Path:
        return self.cache_raw_dir / "17fea9f743bfef1be308b20fc8e69578024c1ab97a1f308c2cee40211ab7b57b.dng"

    def sample_x3f(self) -> Path:
        return self.cache_raw_reference_dir / "010f09b60ae961d7d8c41e1eccb65cbf30fbc6d514a1e7fa3f08031f731c2f48.X3F"

    def sample_iphone12_proraw(self) -> Path:
        return self.cache_proraw_hdr_dir / "iphone12pro-12.dng"

    def sample_ai_model_dir(self) -> Path:
        return self.cache_ai_models_dir / "dualdn-v1-9bd36c18-640-release-20261026/complete"

    def sample_provia_lut(self) -> Path:
        return self.flog2_luts_dir / "FLog2_to_PROVIA_65grid_V.1.00.cube"

    def fixture(self, rel: str) -> Path:
        return self.fixtures_dir / rel

    def shared_fixture(self, rel: str) -> Path:
        return self.shared_fixtures_dir / rel

    def spec(self, rel: str) -> Path:
        return self.specs_dir / rel


def resolve_config(
    build_dir: str | Path | None = None,
    report_dir: str | Path | None = None,
) -> E2EConfig:
    repo_root = resolve_repo_root()
    common_root = resolve_common_root(repo_root)

    raw_build = build_dir or os.environ.get("RAWLAB_E2E_BUILD_DIR", "").strip()
    if raw_build:
        bpath = Path(raw_build)
        resolved_build = bpath if bpath.is_absolute() else (repo_root / bpath)
    else:
        resolved_build = repo_root / "lutools/build-macos"
    resolved_build = canonical_mac_path(resolved_build)

    cli_name = "sony2fuji.exe" if platform.system() == "Windows" else "sony2fuji"
    cli_override = os.environ.get("RAWLAB_E2E_CLI", "").strip()
    if cli_override:
        cli_bin = canonical_mac_path(Path(cli_override).expanduser())
    else:
        cand = resolved_build / cli_name
        if not cand.is_file() and (resolved_build / "bin/Release" / cli_name).is_file():
            cand = resolved_build / "bin/Release" / cli_name
        cli_bin = cand

    shared_cache_dir = common_root / ".cache/shared"
    if not shared_cache_dir.is_dir():
        fallback_cache = repo_root / ".cache/shared"
        if fallback_cache.is_dir():
            shared_cache_dir = fallback_cache

    raw_tmp = os.environ.get("RAWLAB_E2E_TMP_ROOT", "").strip()
    if raw_tmp:
        tpath = Path(raw_tmp).expanduser()
        tmp_root = canonical_mac_path(tpath if tpath.is_absolute() else (repo_root / tpath))
    else:
        tmp_root = canonical_mac_path(repo_root / ".cache/tmp/e2e_perf")

    build_tag = hashlib.sha256(str(resolved_build).encode("utf-8")).hexdigest()[:12]
    bin_dir = tmp_root / "bin" / build_tag

    if report_dir:
        rpath = Path(report_dir)
        resolved_reports = canonical_mac_path(rpath if rpath.is_absolute() else (repo_root / rpath))
    else:
        resolved_reports = tmp_root / "reports"

    effective_root = resolve_build_repo_root(resolved_build, repo_root)

    def _prefer_effective_dir(rel: str) -> Path:
        cand = effective_root / rel
        return cand if cand.is_dir() else (repo_root / rel)

    return E2EConfig(
        repo_root=repo_root,
        common_root=common_root,
        build_dir=resolved_build,
        cli_bin=cli_bin,
        shared_cache_dir=shared_cache_dir,
        cache_raw_dir=shared_cache_dir / "raw",
        cache_raw_reference_dir=shared_cache_dir / "raw-reference",
        cache_proraw_hdr_dir=shared_cache_dir / "proraw-hdr",
        cache_ai_models_dir=shared_cache_dir / "ai-models",
        cache_hdr_codecs_dir=shared_cache_dir / "hdr-codecs",
        cache_hdr_photos_dir=shared_cache_dir / "hdr-photos",
        fixtures_dir=_prefer_effective_dir("lutools/tests/fixtures"),
        shared_fixtures_dir=_prefer_effective_dir("Shared/fixtures"),
        specs_dir=_prefer_effective_dir("Shared/specs"),
        lens_db_dir=_prefer_effective_dir("lutools/third_party/lensfun/version_1"),
        bundled_looks_dir=_prefer_effective_dir("Shared/BundledLooks"),
        flog2_luts_dir=_prefer_effective_dir("lutools/flog-2-new"),
        tmp_root=tmp_root,
        bin_dir=bin_dir,
        reports_dir=resolved_reports,
        work_dir=tmp_root / "work",
    )
