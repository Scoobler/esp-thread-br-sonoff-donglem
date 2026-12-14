import hashlib
import importlib.util
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location("rcp_firmware", ROOT / "tools/release/verify_dongle_m_rcp_firmware.py")
RCP_FIRMWARE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(RCP_FIRMWARE)


class EmbeddedRcpFirmwareVerificationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.path = Path(self.temporary.name) / "mg24.gbl"
        self.data = RCP_FIRMWARE.GBL_HEADER + b"test payload"
        self.expected_sha = hashlib.sha256(self.data).hexdigest()

    def tearDown(self):
        self.temporary.cleanup()

    def test_accepts_exact_gbl_input(self):
        self.path.write_bytes(self.data)
        message = RCP_FIRMWARE.verify_firmware(self.path, len(self.data), self.expected_sha)
        self.assertIn(self.expected_sha, message)

    def test_rejects_missing_input(self):
        with self.assertRaisesRegex(ValueError, "missing firmware input"):
            RCP_FIRMWARE.verify_firmware(self.path, len(self.data), self.expected_sha)

    def test_rejects_incorrect_length(self):
        self.path.write_bytes(self.data)
        with self.assertRaisesRegex(ValueError, "size mismatch"):
            RCP_FIRMWARE.verify_firmware(self.path, len(self.data) + 1, self.expected_sha)

    def test_rejects_incorrect_hash_and_header(self):
        self.path.write_bytes(self.data)
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            RCP_FIRMWARE.verify_firmware(self.path, len(self.data), "0" * 64)
        self.path.write_bytes(b"bad!" + self.data[4:])
        with self.assertRaisesRegex(ValueError, "Gecko GBL header"):
            RCP_FIRMWARE.verify_firmware(self.path, len(self.data), hashlib.sha256(self.path.read_bytes()).hexdigest())
