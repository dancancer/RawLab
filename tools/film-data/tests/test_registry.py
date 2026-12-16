import copy
import json
import unittest

from film_data import SOURCES_FILE
from film_data.registry import REQUIRED_FIELDS, load_registry, validate_document, validate_registry

VALID = {
    "id": "maker-x100-2024-01",
    "publisher": "Maker Inc.",
    "document_number": "X-100",
    "title": "Film X",
    "revision": "Revised 1-24",
    "url": "https://example.com/x100.pdf",
    "mirror": False,
    "sha256": "a" * 64,
    "bytes": 1234,
    "retrieved": "2026-12-16",
    "kind": "manufacturer-datasheet",
    "license_note": "manufacturer data; numbers only",
    "used_for": ["maker-film-x"],
}


def doc(**changes):
    out = copy.deepcopy(VALID)
    out.update(changes)
    return out


class RegistryTests(unittest.TestCase):
    def test_committed_registry_is_valid(self):
        data = json.loads(SOURCES_FILE.read_text(encoding="utf-8"))
        self.assertEqual(validate_registry(data), [])
        self.assertTrue(load_registry(SOURCES_FILE))

    def test_valid_entry(self):
        self.assertEqual(validate_document(VALID), [])

    def test_every_required_field_is_checked(self):
        for field in REQUIRED_FIELDS:
            entry = doc()
            del entry[field]
            errors = validate_document(entry)
            self.assertTrue(any(f"'{field}'" in e for e in errors), (field, errors))

    def test_mirror_needs_a_reason(self):
        self.assertTrue(any("mirror_reason" in e for e in validate_document(doc(mirror=True))))
        self.assertEqual(validate_document(doc(mirror=True, mirror_reason="maker removed the file")), [])

    def test_secondary_needs_approval(self):
        errors = validate_document(doc(kind="secondary"))
        self.assertTrue(any("approved_by" in e for e in errors))
        self.assertTrue(any("approved_on" in e for e in errors))
        self.assertTrue(validate_document(doc(kind="secondary", approved_by="owner", approved_on="2026-13-01")))
        self.assertEqual(validate_document(doc(kind="secondary", approved_by="owner", approved_on="2026-12-16")), [])

    def test_field_formats(self):
        self.assertTrue(validate_document(doc(sha256="A" * 64)))
        self.assertTrue(validate_document(doc(url="http://example.com/x.pdf")))
        self.assertTrue(validate_document(doc(bytes=0)))
        self.assertTrue(validate_document(doc(kind="blog")))
        self.assertTrue(validate_document(doc(id="Maker X")))
        self.assertTrue(validate_document(doc(used_for="maker-film-x")))

    def test_duplicate_ids_and_schema_version(self):
        self.assertTrue(any("duplicate" in e for e in validate_registry({"schema_version": 1, "documents": [VALID, VALID]})))
        self.assertTrue(validate_registry({"schema_version": 2, "documents": [VALID]}))
        self.assertTrue(validate_registry({"documents": "x"}))


if __name__ == "__main__":
    unittest.main()
