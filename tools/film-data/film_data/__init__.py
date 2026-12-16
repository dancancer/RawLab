"""Source registry and vector digitization of manufacturer film and paper data sheets."""

from __future__ import annotations

from pathlib import Path

__version__ = "0.1.0"

PROJECT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = PROJECT_DIR.parents[1]
SOURCES_FILE = PROJECT_DIR / "sources.json"
CHARTS_DIR = PROJECT_DIR / "charts"
DATA_DIR = PROJECT_DIR / "data"
PDF_CACHE_DIR = REPO_ROOT / ".cache" / "shared" / "film-data" / "pdfs"
TMP_DIR = REPO_ROOT / ".cache" / "tmp" / "film-data"
