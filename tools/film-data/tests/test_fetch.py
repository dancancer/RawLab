import hashlib
import http.client
import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from film_data import fetch
from film_data.__main__ import main
from film_data.fetch import FetchError, cached_path, fetch_document, verify_cached

PAYLOAD = b"%PDF-1.4 test payload\n" * 50


def doc(payload=PAYLOAD, **changes):
    out = {
        "id": "maker-x100-2024-01",
        "publisher": "Maker Inc.",
        "document_number": "X-100",
        "title": "Film X",
        "revision": "1",
        "url": "https://example.com/x100.pdf",
        "mirror": False,
        "sha256": hashlib.sha256(payload).hexdigest(),
        "bytes": len(payload),
        "retrieved": "2026-12-16",
        "kind": "manufacturer-datasheet",
        "license_note": "n",
        "used_for": ["maker-film-x"],
    }
    out.update(changes)
    return out


def opener_for(payload):
    calls = []

    def opener(url):
        calls.append(url)
        return io.BytesIO(payload)

    opener.calls = calls
    return opener


class BrokenResponse(io.BytesIO):
    def read(self, size=-1):
        raise http.client.IncompleteRead(b"%PDF-1.4 partial", 100)


class FetchTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.cache = Path(self.tmp.name) / "cache"

    def tearDown(self):
        self.tmp.cleanup()

    def test_download_then_cached(self):
        opener = opener_for(PAYLOAD)
        path, downloaded = fetch_document(doc(), self.cache, opener)
        self.assertTrue(downloaded)
        self.assertEqual(path.read_bytes(), PAYLOAD)
        self.assertEqual(path.name, "maker-x100-2024-01.pdf")
        path, downloaded = fetch_document(doc(), self.cache, opener)
        self.assertFalse(downloaded)
        self.assertEqual(len(opener.calls), 1)
        self.assertEqual(verify_cached(doc(), self.cache), path)

    def test_hash_mismatch_stops_and_leaves_nothing(self):
        with self.assertRaisesRegex(FetchError, "differs from the registered"):
            fetch_document(doc(), self.cache, opener_for(PAYLOAD + b"changed"))
        self.assertEqual(list(self.cache.iterdir()), [])

    def test_size_mismatch_stops(self):
        with self.assertRaisesRegex(FetchError, "bytes"):
            fetch_document(doc(bytes=len(PAYLOAD) + 1), self.cache, opener_for(PAYLOAD))
        self.assertEqual(list(self.cache.iterdir()), [])

    def test_corrupt_cache_is_replaced_only_by_a_verified_download(self):
        self.cache.mkdir()
        (self.cache / "maker-x100-2024-01.pdf").write_bytes(b"corrupt")
        with self.assertRaises(FetchError):
            verify_cached(doc(), self.cache)
        fetch_document(doc(), self.cache, opener_for(PAYLOAD))
        self.assertEqual(verify_cached(doc(), self.cache).read_bytes(), PAYLOAD)

    def test_protocol_error_is_a_fetch_error(self):
        with self.assertRaisesRegex(FetchError, "download failed.*IncompleteRead"):
            fetch_document(doc(), self.cache, lambda url: BrokenResponse())
        self.assertEqual(list(self.cache.iterdir()), [])

    def test_cli_continues_after_a_protocol_error(self):
        other = b"%PDF-1.4 another document\n" * 20
        docs = [doc(), doc(other, id="maker-y200-2024-01", url="https://example.com/y200.pdf")]
        sources = Path(self.tmp.name) / "sources.json"
        sources.write_text(json.dumps({"schema_version": 1, "documents": docs}), encoding="utf-8")

        def opener(url):
            return BrokenResponse() if url.endswith("x100.pdf") else io.BytesIO(other)

        with mock.patch.object(fetch, "_urlopen", opener):
            with mock.patch("sys.stderr", new_callable=io.StringIO) as err, mock.patch("sys.stdout", new_callable=io.StringIO) as out:
                status = main(["--sources", str(sources), "--cache-dir", str(self.cache), "fetch"])
        self.assertEqual(status, 1)
        self.assertIn("maker-x100-2024-01: download failed", err.getvalue())
        self.assertIn("downloaded: maker-y200-2024-01", out.getvalue())
        self.assertEqual(sorted(p.name for p in self.cache.iterdir()), ["maker-y200-2024-01.pdf"])

    def test_missing_cache_entry(self):
        with self.assertRaisesRegex(FetchError, "missing"):
            verify_cached(doc(), self.cache)

    def test_cli_exits_non_zero_on_mismatch(self):
        sources = Path(self.tmp.name) / "sources.json"
        sources.write_text(json.dumps({"schema_version": 1, "documents": [doc()]}), encoding="utf-8")
        with mock.patch.object(fetch, "_urlopen", opener_for(b"something else")):
            with mock.patch("sys.stderr", new_callable=io.StringIO) as err:
                status = main(["--sources", str(sources), "--cache-dir", str(self.cache), "fetch"])
        self.assertEqual(status, 1)
        self.assertIn("differs from the registered", err.getvalue())
        with mock.patch.object(fetch, "_urlopen", opener_for(PAYLOAD)):
            with mock.patch("sys.stdout", new_callable=io.StringIO):
                status = main(["--sources", str(sources), "--cache-dir", str(self.cache), "fetch"])
        self.assertEqual(status, 0)



class CacheNameTests(unittest.TestCase):
    def test_cache_keeps_the_extension_of_the_address(self):
        cache = Path("/cache")
        self.assertEqual(cached_path(doc(url="https://example.com/x100.pdf"), cache).name, "maker-x100-2024-01.pdf")
        self.assertEqual(cached_path(doc(url="https://example.com/D65.CSV"), cache).name, "maker-x100-2024-01.csv")
        self.assertEqual(cached_path(doc(url="https://example.com/t.lucb?raw=1"), cache).name, "maker-x100-2024-01.lucb")

    def test_address_without_extension_is_cached_as_pdf(self):
        url = "https://example.com/amfile/file/download/file/1903/product/691/"
        self.assertEqual(cached_path(doc(url=url), Path("/cache")).name, "maker-x100-2024-01.pdf")

    def test_odd_extension_is_not_put_into_the_file_name(self):
        url = "https://example.com/data.tar%20gz"
        self.assertEqual(cached_path(doc(url=url), Path("/cache")).name, "maker-x100-2024-01.bin")

    def test_csv_document_is_fetched_and_verified_under_its_extension(self):
        with tempfile.TemporaryDirectory() as tmp:
            cache = Path(tmp)
            csv_doc = doc(url="https://example.com/data.csv")
            path, downloaded = fetch_document(csv_doc, cache, lambda url: io.BytesIO(PAYLOAD))
            self.assertTrue(downloaded)
            self.assertEqual(path.name, "maker-x100-2024-01.csv")
            self.assertEqual(verify_cached(csv_doc, cache), path)


if __name__ == "__main__":
    unittest.main()
