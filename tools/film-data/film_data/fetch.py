"""Download registered documents into the local cache and verify their SHA-256."""

from __future__ import annotations

import hashlib
import http.client
import os
import re
import urllib.request
from urllib.parse import urlsplit
from pathlib import Path
from typing import Callable

from . import __version__

USER_AGENT = f"rawlab-film-data/{__version__}"


class FetchError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


_SUFFIX = re.compile(r"^\.[a-z0-9]{1,8}$")


def cache_suffix(doc: dict) -> str:
    """Extension of the cached file, taken from the download address.

    CIE 数据是 CSV，二手转录可能是文本文件，存成 .pdf 会误导；地址没有扩展名时（例如
    Ilford 的下载地址）按 PDF 处理，形状异常的扩展名一律存成 .bin，不拼进文件名。
    """
    suffix = Path(urlsplit(doc["url"]).path).suffix.lower()
    if not suffix:
        return ".pdf"
    return suffix if _SUFFIX.match(suffix) else ".bin"


def cached_path(doc: dict, cache_dir: Path) -> Path:
    return Path(cache_dir) / f"{doc['id']}{cache_suffix(doc)}"


def verify_cached(doc: dict, cache_dir: Path) -> Path:
    """Return the cached file of a document; raise FetchError if it is missing or its hash differs."""
    path = cached_path(doc, cache_dir)
    if not path.is_file():
        raise FetchError(f"{doc['id']}: {path} is missing; run 'fetch' first")
    actual = sha256_file(path)
    if actual != doc["sha256"]:
        raise FetchError(f"{doc['id']}: {path} has sha256 {actual}, expected {doc['sha256']}")
    return path


def _urlopen(url: str):
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    # urllib 会读取 https_proxy 环境变量；内网直连失败时可借本机代理重试
    return urllib.request.urlopen(request, timeout=120)


def fetch_document(doc: dict, cache_dir: Path, opener: Callable | None = None) -> tuple[Path, bool]:
    """Download one document unless a verified copy is cached.

    Returns the cached path and whether a download happened. The download goes to a temporary
    file first; it replaces the cache entry only when the hash and size match.
    """
    opener = opener or _urlopen
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    target = cached_path(doc, cache_dir)
    if target.is_file() and sha256_file(target) == doc["sha256"]:
        return target, False
    part = target.with_name(target.name + ".part")
    digest = hashlib.sha256()
    size = 0
    try:
        try:
            with opener(doc["url"]) as response, open(part, "wb") as out:
                for block in iter(lambda: response.read(1 << 16), b""):
                    digest.update(block)
                    size += len(block)
                    out.write(block)
        except http.client.HTTPException as exc:
            # IncompleteRead 等协议错误不是 OSError，命令行接不住，会中断后面所有文档的下载
            raise FetchError(f"{doc['id']}: download failed after {size} bytes: {exc!r}") from exc
        actual = digest.hexdigest()
        if actual != doc["sha256"]:
            raise FetchError(
                f"{doc['id']}: downloaded sha256 {actual} ({size} bytes) differs from the registered "
                f"{doc['sha256']} ({doc['bytes']} bytes); the document may have changed upstream. Stopped."
            )
        if size != doc["bytes"]:
            raise FetchError(f"{doc['id']}: downloaded {size} bytes, registered {doc['bytes']}")
        os.replace(part, target)
    finally:
        if part.exists():
            part.unlink()
    return target, True
