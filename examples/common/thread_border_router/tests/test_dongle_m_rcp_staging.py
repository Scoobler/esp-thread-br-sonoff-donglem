"""Synthetic staging fixtures for the fixed Dongle-M MG24 transfer contract."""

import hashlib
import json
import unittest


EXPECTED_VERSION = "2.4.5"
EXPECTED_BAUD = 460800
GBL_TAG = bytes((0xEB, 0x17, 0xA6, 0x03))


def validate(metadata_bytes, image):
    metadata = json.loads(metadata_bytes)
    required = {"schema_version", "firmware_version", "expected_uart_baud", "image_path", "image_length", "image_sha256"}
    if set(metadata) < required:
        raise ValueError("metadata fields missing")
    if metadata["schema_version"] != 1 or metadata["firmware_version"] != EXPECTED_VERSION:
        raise ValueError("unexpected metadata version")
    if metadata["expected_uart_baud"] != EXPECTED_BAUD or metadata["image_path"] != "/dongle_rcp/mg24.gbl":
        raise ValueError("unexpected image target")
    if not isinstance(metadata["image_length"], int) or metadata["image_length"] <= 0 or metadata["image_length"] > 640 * 1024:
        raise ValueError("unsafe image length")
    if len(metadata["image_sha256"]) != 64 or metadata["image_length"] != len(image):
        raise ValueError("image length mismatch")
    if not image.startswith(GBL_TAG) or hashlib.sha256(image).hexdigest() != metadata["image_sha256"].lower():
        raise ValueError("image signature or checksum mismatch")


class StagingValidationTests(unittest.TestCase):
    def setUp(self):
        self.image = GBL_TAG + b"synthetic-gbl-data" * 32
        self.metadata = {
            "schema_version": 1,
            "firmware_version": EXPECTED_VERSION,
            "expected_uart_baud": EXPECTED_BAUD,
            "image_path": "/dongle_rcp/mg24.gbl",
            "image_length": len(self.image),
            "image_sha256": hashlib.sha256(self.image).hexdigest(),
        }

    def encoded(self):
        return json.dumps(self.metadata).encode()

    def test_accepts_complete_synthetic_image(self):
        validate(self.encoded(), self.image)

    def test_rejects_missing_or_corrupt_metadata(self):
        del self.metadata["image_sha256"]
        with self.assertRaises(ValueError):
            validate(self.encoded(), self.image)
        with self.assertRaises(json.JSONDecodeError):
            validate(b'{"schema_version":', self.image)

    def test_rejects_truncated_and_corrupt_image(self):
        with self.assertRaises(ValueError):
            validate(self.encoded(), self.image[:-1])
        broken = bytearray(self.image)
        broken[-1] ^= 1
        with self.assertRaises(ValueError):
            validate(self.encoded(), broken)

    def test_rejects_wrong_version_baud_and_header(self):
        self.metadata["firmware_version"] = "2.4.4"
        with self.assertRaises(ValueError):
            validate(self.encoded(), self.image)
        self.metadata["firmware_version"] = EXPECTED_VERSION
        self.metadata["expected_uart_baud"] = 115200
        with self.assertRaises(ValueError):
            validate(self.encoded(), self.image)
        self.metadata["expected_uart_baud"] = EXPECTED_BAUD
        self.metadata["image_sha256"] = hashlib.sha256(b"bad" + self.image[3:]).hexdigest()
        with self.assertRaises(ValueError):
            validate(self.encoded(), b"bad" + self.image[3:])


if __name__ == "__main__":
    unittest.main()
