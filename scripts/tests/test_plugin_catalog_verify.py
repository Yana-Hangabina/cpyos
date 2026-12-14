"""Device-side catalog budget gate in scripts/verify_plugin_catalog.py.

The firmware parses the whole manifest before it downloads anything, and a row
count above kMaxCatalogEntries rejects the catalog outright: every fetch then
answers "catalog has too many entries", which breaks update checks and converter
auto-install while the release gate stays green. The shipped 18-row catalog
outgrew a 16-row cap exactly that way; these tests pin both the shipped size and
the cap itself.
"""
from __future__ import annotations

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from verify_plugin_catalog import DEVICE_CATALOG_HEADER, DEVICE_CAP_RE, check_device_budget, parse_manifest  # noqa: E402


class PluginCatalogDeviceBudget(unittest.TestCase):
    """The firmware parses the whole manifest before it downloads anything.

    A row count above kMaxCatalogEntries rejects the catalog outright, which
    surfaces as "catalog has too many entries" on the device.
    """

    def test_shipped_catalog_fits_the_device_cap(self):
        manifest = pathlib.Path(__file__).resolve().parents[2] / "site/plugins/manifest-v1.txt"
        rows = parse_manifest(manifest.read_text(encoding="utf-8"), [])
        self.assertTrue(rows)
        errors: list[str] = []
        check_device_budget(rows, errors)
        self.assertEqual(errors, [])

    def test_overflow_past_the_cap_is_rejected(self):
        cap = int(DEVICE_CAP_RE.search(DEVICE_CATALOG_HEADER.read_text(encoding="utf-8")).group(1))
        exact: list[str] = []
        check_device_budget([{"id": f"p{i}"} for i in range(cap)], exact)
        self.assertEqual(exact, [])
        errors: list[str] = []
        check_device_budget([{"id": f"p{i}"} for i in range(cap + 1)], errors)
        self.assertEqual(len(errors), 1)
        self.assertIn("kMaxCatalogEntries", errors[0])


if __name__ == "__main__":
    unittest.main()
