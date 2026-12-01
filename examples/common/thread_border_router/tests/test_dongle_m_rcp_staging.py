"""Synthetic staging fixtures for the fixed Dongle-M MG24 transfer contract."""

import hashlib
import json
import unittest


EXPECTED_VERSION = "2.4.4"
EXPECTED_BAUD = 115200
GBL_TAG = bytes((0xEB, 0x17, 0xA6, 0x03))


def post_update_verified(transfer_result, detected_baud, expected_baud, ncp_version):
    """Model the final gate: EOT-complete/provisional plus verified Spinel evidence."""
    return (transfer_result in {"complete", "provisional"} and
            detected_baud == expected_baud and bool(ncp_version))


def observe_completion(reads, window_ms=10000, read_timeout_ms=250):
    """Model the tick-deadline loop; None represents a timed-out UART read."""
    elapsed_ms = 0
    status = ""
    for value in reads:
        if elapsed_ms >= window_ms:
            break
        if value is None:
            elapsed_ms += min(read_timeout_ms, window_ms - elapsed_ms)
            continue
        status += chr(value)
        status = status[-127:]
        lowered = status.lower()
        if "serial upload complete" in lowered:
            return "complete"
        if ("serial upload aborted" in lowered or "bl_err_" in lowered or
                "upload error" in lowered or "upload failed" in lowered):
            return "error"
    return "timeout"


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
        self.metadata["firmware_version"] = "2.4.5"
        with self.assertRaises(ValueError):
            validate(self.encoded(), self.image)
        self.metadata["firmware_version"] = EXPECTED_VERSION
        self.metadata["expected_uart_baud"] = 460800
        with self.assertRaises(ValueError):
            validate(self.encoded(), self.image)
        self.metadata["expected_uart_baud"] = EXPECTED_BAUD
        self.metadata["image_sha256"] = hashlib.sha256(b"bad" + self.image[3:]).hexdigest()
        with self.assertRaises(ValueError):
            validate(self.encoded(), b"bad" + self.image[3:])

    def test_embedded_ncp_version_is_logged_but_not_matched_to_package_label(self):
        self.assertTrue(post_update_verified("complete", EXPECTED_BAUD, EXPECTED_BAUD,
                                              "SL-OPENTHREAD/2.4.5.0 build 2026-11-01"))
        self.assertTrue(post_update_verified("complete", EXPECTED_BAUD, EXPECTED_BAUD,
                                              "SL-OPENTHREAD/2.4.4.0 build 2026-09-15"))
        self.assertFalse(post_update_verified("complete", 460800, EXPECTED_BAUD,
                                               "SL-OPENTHREAD/2.4.4.0 build 2026-09-15"))
        self.assertFalse(post_update_verified("complete", EXPECTED_BAUD, EXPECTED_BAUD, ""))

    def test_provisional_eot_requires_successful_spinel_verification(self):
        self.assertTrue(post_update_verified("provisional", EXPECTED_BAUD, EXPECTED_BAUD,
                                             "SL-OPENTHREAD/2.4.5.0_GitHub-797150858; EFR32; Aug 3 2026 18:24:07"))
        self.assertFalse(post_update_verified("provisional", 460800, EXPECTED_BAUD,
                                              "SL-OPENTHREAD/2.4.5.0"))
        self.assertFalse(post_update_verified("provisional", EXPECTED_BAUD, EXPECTED_BAUD, ""))
        self.assertFalse(post_update_verified("error", EXPECTED_BAUD, EXPECTED_BAUD,
                                              "SL-OPENTHREAD/2.4.5.0"))

    def test_completion_deadline_survives_immediately_buffered_bytes(self):
        prefix = b"bootloader status: " * 4
        reads = list(prefix + b"Serial upload ") + list(b"complete\r\n")
        self.assertEqual(observe_completion(reads), "complete")

    def test_completion_deadline_expires_after_actual_wait_window(self):
        reads = [ord("x")] * 200 + [None] * 40
        self.assertEqual(observe_completion(reads), "timeout")

    def test_completion_error_is_detected_across_fragments(self):
        self.assertEqual(observe_completion(list(b"Serial upload aborted: ") +
                                            list(b"BL_ERR_CRC\r\n")), "error")

if __name__ == "__main__":
    unittest.main()
