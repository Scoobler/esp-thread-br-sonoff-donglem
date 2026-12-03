"""Regression tests for Dongle-M Web UI SPIFFS ownership."""

import unittest


def web_storage_mount_count(upstream_web_start, dongle_web_gate):
    """Model the single owner of the web_storage SPIFFS registration."""
    upstream_mount = upstream_web_start and not dongle_web_gate
    gate_mount = dongle_web_gate
    return int(upstream_mount) + int(gate_mount)


class WebStorageOwnershipTests(unittest.TestCase):
    def test_dongle_web_gate_prevents_duplicate_web_storage_mount(self):
        self.assertEqual(web_storage_mount_count(True, True), 1)
        self.assertEqual(web_storage_mount_count(True, False), 1)
        self.assertEqual(web_storage_mount_count(False, True), 1)


if __name__ == "__main__":
    unittest.main()
