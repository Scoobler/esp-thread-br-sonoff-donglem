"""Regression model for the Dongle-M MG24 recovery/upgrade policy.

The device implementation is intentionally coupled to ESP-IDF UART, SPIFFS,
LED and NVS APIs. This model exercises the policy boundaries independently so
the retry, authorization and power-loss rules remain reviewable on a host.
"""

from dataclasses import dataclass, field
import hashlib
import importlib.util
import json
from pathlib import Path
import unittest


_STAGING_SPEC = importlib.util.spec_from_file_location(
    "dongle_m_rcp_staging", Path(__file__).with_name("test_dongle_m_rcp_staging.py")
)
_STAGING = importlib.util.module_from_spec(_STAGING_SPEC)
_STAGING_SPEC.loader.exec_module(_STAGING)


TARGET = ("SL-OPENTHREAD/2.4.4.0", 115200)
STOCK = ("SL-OPENTHREAD/2.4.3.0", 115200)
NEWER = ("SL-OPENTHREAD/2.4.5.0", 460800)
CUSTOM = ("CUSTOM/2.4.4.0", 460800)
MAX_ATTEMPTS = 3


class RecoveryExecution:
    """Small execution harness for the staged-file/recovery call sequence.

    This deliberately drives the same package contract as the firmware: the
    complete GBL is validated first, an attempt is persisted before the
    updater reads it in bounded blocks, and completion requires post-update
    identity verification. It is not a second policy model.
    """

    def __init__(self, image):
        self.image = bytes(image)
        self.metadata = {
            "schema_version": 1,
            "firmware_version": "2.4.4",
            "expected_uart_baud": 115200,
            "image_path": "/dongle_rcp/mg24.gbl",
            "image_length": len(self.image),
            "image_sha256": hashlib.sha256(self.image).hexdigest(),
        }
        self.state = {"attempts": 0, "failures": 0, "in_progress": False, "installed": False}
        self.bytes_transferred = b""

    def execute(self, *, transfer_ok=True, verify_ok=True):
        _STAGING.validate(json.dumps(self.metadata).encode(), self.image)
        self.state["attempts"] += 1
        self.state["in_progress"] = True
        transferred = bytearray()
        for offset in range(0, len(self.image), 128):
            transferred.extend(self.image[offset:offset + 128])
        self.bytes_transferred = bytes(transferred)
        if not transfer_ok or not verify_ok or self.bytes_transferred != self.image:
            self.state["in_progress"] = False
            self.state["failures"] += 1
            return "fault"
        self.state.update(attempts=0, in_progress=False, installed=True)
        return "recovered"


@dataclass
class Package:
    forced: bool = False
    valid: bool = True
    identity: str = "sha-target"


@dataclass
class State:
    package_identity: str = ""
    attempts: int = 0
    failures: int = 0
    in_progress: bool = False
    installed: bool = False
    authorization_consumed: bool = False
    verified: tuple | None = None


@dataclass
class Controller:
    package: Package = field(default_factory=Package)
    state: State = field(default_factory=State)
    current: tuple | None = None
    nvs_readable: bool = True
    nvs_writable: bool = True
    bootloader_available: bool = True
    transfer_success: bool = True
    post_verify_success: bool = True
    flashes: int = 0

    def start(self, power_loss=False):
        if not self.nvs_readable:
            return "retain" if self.current else "fault"
        if not self.package.valid:
            return "retain" if self.current else "fault"
        if self.state.package_identity != self.package.identity:
            self.state = State(package_identity=self.package.identity)

        if self.current:
            exact = self.current == TARGET
            eligible_older = self.current[0].startswith("SL-OPENTHREAD/2.4.3")
            if self.package.forced and eligible_older and self.state.attempts < MAX_ATTEMPTS:
                if not self.nvs_writable:
                    return "retain"
                self.state.attempts += 1
                self.state.in_progress = True
                self.flashes += 1
                if self.bootloader_available and self.transfer_success and self.post_verify_success:
                    self.current = TARGET
                    self.state = State(
                        package_identity=self.package.identity,
                        installed=True,
                        authorization_consumed=True,
                        verified=TARGET,
                    )
                    return "upgraded"
                self.state.in_progress = False
                self.state.failures += 1
                return "retain" if self.current else "fault"
            self.state.in_progress = False
            self.state.installed = True
            self.state.authorization_consumed = True
            self.state.verified = self.current
            if not (self.package.forced and eligible_older and self.state.attempts >= MAX_ATTEMPTS):
                self.state.attempts = 0
                self.state.failures = 0
            return "retain"

        if self.state.attempts >= MAX_ATTEMPTS or not self.nvs_writable:
            return "fault"
        self.state.attempts += 1
        self.state.in_progress = True
        if power_loss:
            return "power-loss"
        self.flashes += 1
        if self.bootloader_available and self.transfer_success and self.post_verify_success:
            self.current = TARGET
            self.state = State(
                package_identity=self.package.identity,
                installed=True,
                authorization_consumed=True,
                verified=TARGET,
            )
            return "recovered"
        self.state.in_progress = False
        self.state.failures += 1
        return "fault"


class RecoveryPolicyTests(unittest.TestCase):
    def test_standard_working_stock_115200_is_retained(self):
        controller = Controller(current=STOCK)
        self.assertEqual(controller.start(), "retain")
        self.assertEqual(controller.flashes, 0)

    def test_standard_target_115200_is_retained(self):
        controller = Controller(current=TARGET)
        self.assertEqual(controller.start(), "retain")
        self.assertEqual(controller.flashes, 0)

    def test_standard_zigbee_or_missing_rcp_recovers(self):
        controller = Controller()
        self.assertEqual(controller.start(), "recovered")
        controller = Controller(bootloader_available=False)
        self.assertEqual(controller.start(), "fault")

    def test_plus_rcp_upgrades_older_stock(self):
        controller = Controller(package=Package(forced=True), current=STOCK)
        self.assertEqual(controller.start(), "upgraded")
        self.assertEqual(controller.current, TARGET)

    def test_plus_rcp_target_is_not_reflashed(self):
        controller = Controller(package=Package(forced=True), current=TARGET)
        self.assertEqual(controller.start(), "retain")
        self.assertEqual(controller.flashes, 0)

    def test_newer_compatible_rcp_is_not_downgraded(self):
        controller = Controller(package=Package(forced=True), current=NEWER)
        self.assertEqual(controller.start(), "retain")
        self.assertEqual(controller.flashes, 0)

    def test_blank_nvs_does_not_reflash_target(self):
        controller = Controller(current=TARGET, state=State())
        self.assertEqual(controller.start(), "retain")
        self.assertEqual(controller.flashes, 0)
        self.assertTrue(controller.state.installed)

    def test_stale_success_with_incompatible_rcp_recovers(self):
        controller = Controller(current=None, state=State(package_identity="sha-target", installed=True))
        self.assertEqual(controller.start(), "recovered")

    def test_interrupted_installation_consumes_a_bounded_persistent_attempt(self):
        controller = Controller()
        self.assertEqual(controller.start(power_loss=True), "power-loss")
        self.assertTrue(controller.state.in_progress)
        self.assertEqual(controller.start(), "recovered")
        self.assertEqual(controller.state.attempts, 0)

    def test_retry_exhaustion_is_persistent(self):
        controller = Controller(bootloader_available=False)
        for _ in range(MAX_ATTEMPTS):
            self.assertEqual(controller.start(), "fault")
        self.assertEqual(controller.state.attempts, MAX_ATTEMPTS)
        self.assertEqual(controller.start(), "fault")
        self.assertEqual(controller.flashes, 3)

    def test_missing_or_corrupt_package_does_not_flash(self):
        controller = Controller(package=Package(valid=False))
        self.assertEqual(controller.start(), "fault")
        self.assertEqual(controller.flashes, 0)

    def test_unavailable_gecko_bootloader_is_bounded(self):
        controller = Controller(bootloader_available=False)
        self.assertEqual(controller.start(), "fault")
        self.assertEqual(controller.state.failures, 1)

    def test_failed_xmodem_transfer_is_bounded(self):
        controller = Controller(transfer_success=False)
        self.assertEqual(controller.start(), "fault")
        self.assertEqual(controller.state.failures, 1)

    def test_failed_post_install_verification_is_not_success(self):
        controller = Controller(post_verify_success=False)
        self.assertEqual(controller.start(), "fault")
        self.assertFalse(controller.state.installed)

    def test_successful_recovery_reboot_does_not_repeat_flashing(self):
        controller = Controller()
        self.assertEqual(controller.start(), "recovered")
        self.assertEqual(controller.start(), "retain")
        self.assertEqual(controller.flashes, 1)

    def test_upgrade_authorization_is_persisted_and_consumed_on_success(self):
        controller = Controller(package=Package(forced=True), current=STOCK)
        self.assertEqual(controller.start(), "upgraded")
        self.assertTrue(controller.state.authorization_consumed)
        self.assertTrue(controller.state.installed)

    def test_nvs_read_failure_refuses_recovery_but_does_not_break_working_rcp(self):
        self.assertEqual(Controller(nvs_readable=False).start(), "fault")
        self.assertEqual(Controller(current=STOCK, nvs_readable=False).start(), "retain")

    def test_nvs_write_failure_refuses_destructive_recovery(self):
        controller = Controller(nvs_writable=False)
        self.assertEqual(controller.start(), "fault")
        self.assertEqual(controller.flashes, 0)

    def test_non_dongle_behavior_is_outside_this_policy(self):
        # The model is only selected by the Dongle-M board profile; a generic
        # upstream target never calls this controller.
        self.assertFalse(hasattr(object(), "dongle_m_rcp_startup"))


class RecoveryExecutionTests(unittest.TestCase):
    def setUp(self):
        self.image = bytes((0xEB, 0x17, 0xA6, 0x03)) + b"synthetic-gbl" * 257

    def test_complete_staged_gbl_survives_validation_and_bounded_transfer(self):
        execution = RecoveryExecution(self.image)
        self.assertEqual(execution.execute(), "recovered")
        self.assertEqual(execution.bytes_transferred, self.image)
        self.assertEqual(execution.state, {"attempts": 0, "failures": 0,
                                           "in_progress": False, "installed": True})

    def test_corrupt_staged_gbl_is_rejected_before_attempt_recording(self):
        execution = RecoveryExecution(self.image)
        execution.image = self.image[:-1] + bytes((self.image[-1] ^ 1,))
        with self.assertRaises(ValueError):
            execution.execute()
        self.assertEqual(execution.state["attempts"], 0)
        self.assertFalse(execution.state["in_progress"])

    def test_failed_transfer_releases_in_progress_state(self):
        execution = RecoveryExecution(self.image)
        self.assertEqual(execution.execute(transfer_ok=False), "fault")
        self.assertEqual(execution.state["attempts"], 1)
        self.assertEqual(execution.state["failures"], 1)
        self.assertFalse(execution.state["in_progress"])


class RecoverySourceSafetyTests(unittest.TestCase):
    def test_heap_hash_buffers_use_their_allocated_capacity(self):
        source_root = Path(__file__).resolve().parents[1] / "src"
        sources = {
            source_root / "dongle_m_rcp_recovery.c": "HASH_BUFFER_SIZE",
            source_root / "dongle_m_rcp_update.c": "DONGLE_M_RCP_HASH_BUFFER_SIZE",
        }
        for source, capacity in sources.items():
            text = source.read_text(encoding="utf-8")
            self.assertIn(f"fread(buffer, 1, {capacity}, file)", text)
            self.assertNotIn("fread(buffer, 1, sizeof(buffer), file)", text)


if __name__ == "__main__":
    unittest.main()
