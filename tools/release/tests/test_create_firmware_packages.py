"""Tests for deterministic, non-destructive Dongle-M v3 package creation."""
import copy
import importlib.util
import json
import os
import struct
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location("packages", ROOT / "tools" / "release" / "create_firmware_packages.py")
PACKAGES = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PACKAGES)


def spiffsgen_path():
    idf_path = os.environ.get("IDF_PATH")
    if not idf_path:
        return None
    path = Path(idf_path) / "components/spiffs/spiffsgen.py"
    return path if path.is_file() else None


def partition_table(layout):
    entries = []
    for label, (offset, size) in layout.items():
        ptype = 0 if label.startswith("ota_") else 1
        subtype = 0 if label == "otadata" else 2
        entries.append(struct.pack("<HBBII16sI", 0x50AA, ptype, subtype, offset, size,
                                   label.encode().ljust(16, b"\x00"), 0))
    return b"".join(entries) + b"\xeb\xeb" + b"\x00" * 30


@unittest.skipUnless(spiffsgen_path(), "ESP-IDF spiffsgen.py is required")
class FirmwarePackageTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.build = self.root / "build"
        self.build.mkdir()
        (self.build / "boot.bin").write_bytes(b"\xe9BOOT")
        (self.build / "partition-table.bin").write_bytes(partition_table(PACKAGES.RCP_LAYOUT))
        (self.build / "app.bin").write_bytes(b"\xe9APPTEST")
        (self.build / "web.bin").write_bytes(b"WEBTEST")
        (self.build / "flasher_args.json").write_text(json.dumps({"flash_files": {
            "0x1000": "boot.bin", "0x8000": "partition-table.bin", "0x20000": "app.bin", "0x620000": "web.bin"
        }}), encoding="utf-8")
        self.rcp = self.root / "synthetic-test.gbl"
        self.rcp.write_bytes(bytes((0xEB, 0x17, 0xA6, 0x03)) + b"SYNTHETIC-MG24-RCP\x00" * 16)
        self.spiffsgen = spiffsgen_path()

    def create(self, directory):
        return PACKAGES.create_packages(self.build, directory, "v3.0.0-test", "82e0b18", "v3.0.0-test",
                                        self.rcp, "2.4.5", 460800, self.spiffsgen)

    @staticmethod
    def segment(manifest, payload, role):
        segment = next(item for item in manifest["flash"]["segments"] if item["role"] == role)
        start = segment["payload_offset"]
        return payload[start:start + segment["length"]]

    def test_layout_offsets_and_boundaries(self):
        self.assertEqual(PACKAGES.RCP_LAYOUT["rcp_fw"], (0x6A0000, 0xA0000))
        partitions = sorted((offset, offset + size, label) for label, (offset, size) in PACKAGES.RCP_LAYOUT.items())
        for (_, end, label), (next_start, _, next_label) in zip(partitions, partitions[1:]):
            self.assertLessEqual(end, next_start, f"{label} overlaps {next_label}")
        self.assertEqual(PACKAGES.RCP_LAYOUT["web_storage"][0] + PACKAGES.RCP_LAYOUT["web_storage"][1], 0x6A0000)

    def test_spiffs_sample_check_allows_page_metadata_between_chunks(self):
        data = b"0123456789abcdef"
        serialized = b"01234567SPIFFS-PAGE-METADATA89abcdef"
        self.assertTrue(PACKAGES._contains_sampled_file_data(serialized, data))
        self.assertFalse(PACKAGES._contains_sampled_file_data(serialized, b"0123456789abcdeg"))

    def test_upgrade_preserves_persistent_partitions(self):
        manifest, _payload = PACKAGES.read_package(self.create(self.root / "one")["upgrade"])
        self.assertFalse(manifest["flash"]["destructive"])
        for segment in manifest["flash"]["segments"]:
            start = segment["flash_offset"]
            end = start + segment["length"]
            for protected_start, protected_size in PACKAGES.PROTECTED_PARTITIONS:
                self.assertFalse(start < protected_start + protected_size and protected_start < end)
        self.assertEqual([segment["flash_offset"] for segment in manifest["flash"]["segments"]],
                         [0x8000, 0x20000, 0x320000, 0x620000, 0x6A0000])
        rcp_segment = manifest["flash"]["segments"][-1]
        self.assertEqual(rcp_segment["length"], PACKAGES.RCP_PARTITION_SIZE)

    def test_package_ids_and_bytes_are_deterministic(self):
        first = self.create(self.root / "first")
        second = self.create(self.root / "second")
        for variant in PACKAGES.VARIANTS:
            first_manifest, _ = PACKAGES.read_package(first[variant])
            second_manifest, _ = PACKAGES.read_package(second[variant])
            self.assertEqual(first_manifest["package_id"], second_manifest["package_id"])
            self.assertEqual(first[variant].read_bytes(), second[variant].read_bytes())

    def test_all_variants_embed_the_same_rcp_and_forced_policy_differs(self):
        outputs = self.create(self.root / "variants")
        parsed = {variant: PACKAGES.read_package(path) for variant, path in outputs.items()}
        manifests = {variant: item[0] for variant, item in parsed.items()}
        rcp_hashes = {manifest["rcp"]["image_sha256"] for manifest in manifests.values()}
        self.assertEqual(len(rcp_hashes), 1)
        storage_images = {variant: self.segment(manifest, parsed[variant][1], "rcp_fw")
                          for variant, manifest in manifests.items()}
        for image in storage_images.values():
            self.assertEqual(len(image), PACKAGES.RCP_PARTITION_SIZE)
            self.assertIn(PACKAGES.RCP_METADATA_PATH.encode(), image)
            self.assertIn(PACKAGES.RCP_IMAGE_PATH.encode(), image)
            self.assertTrue(PACKAGES._contains_sampled_file_data(image, self.rcp.read_bytes()))
        self.assertFalse(manifests["full"]["rcp"]["force_update_once"])
        self.assertFalse(manifests["upgrade"]["rcp"]["force_update_once"])
        self.assertTrue(manifests["full+rcp"]["rcp"]["force_update_once"])
        self.assertTrue(manifests["upgrade+rcp"]["rcp"]["force_update_once"])
        self.assertNotEqual(manifests["full"]["rcp"]["update_id"], manifests["full+rcp"]["rcp"]["update_id"])
        self.assertNotEqual(manifests["full"]["package_id"], manifests["full+rcp"]["package_id"])
        normal_metadata = PACKAGES._rcp_storage_metadata(
            manifests["full"]["package_id"], manifests["full"]["rcp"]["update_id"], False,
            "2.4.5", 460800, self.rcp.read_bytes()
        )
        forced_metadata = PACKAGES._rcp_storage_metadata(
            manifests["full+rcp"]["package_id"], manifests["full+rcp"]["rcp"]["update_id"], True,
            "2.4.5", 460800, self.rcp.read_bytes()
        )
        self.assertTrue(PACKAGES._contains_sampled_file_data(
            storage_images["full"], PACKAGES._canonical_json(normal_metadata) + b"\n"
        ))
        self.assertTrue(PACKAGES._contains_sampled_file_data(
            storage_images["full+rcp"], PACKAGES._canonical_json(forced_metadata) + b"\n"
        ))
        self.assertTrue(manifests["full"]["flash"]["destructive"])
        self.assertFalse(manifests["upgrade"]["flash"]["destructive"])

    def test_generated_variants_satisfy_runtime_recovery_contract(self):
        outputs = self.create(self.root / "runtime-contract")
        source_image = self.rcp.read_bytes()
        for variant, package_path in outputs.items():
            manifest, payload = PACKAGES.read_package(package_path)
            rcp = manifest["rcp"]
            storage = self.segment(manifest, payload, "rcp_fw")
            self.assertTrue(source_image.startswith(bytes((0xEB, 0x17, 0xA6, 0x03))))
            self.assertEqual(rcp["image_path"], "/dongle_rcp/mg24.gbl")
            self.assertEqual(rcp["image_length"], len(source_image))
            self.assertEqual(rcp["image_sha256"], PACKAGES._sha256(source_image))
            self.assertEqual(rcp["expected_uart_baud"], 460800)
            self.assertEqual(rcp["firmware_version"], "2.4.5")
            self.assertIn(PACKAGES.RCP_IMAGE_PATH.encode(), storage)
            self.assertIn(PACKAGES.RCP_METADATA_PATH.encode(), storage)
            self.assertTrue(PACKAGES._contains_sampled_file_data(storage, source_image))
            metadata = PACKAGES._rcp_storage_metadata(
                manifest["package_id"], rcp["update_id"], rcp["force_update_once"],
                rcp["firmware_version"], rcp["expected_uart_baud"], source_image
            )
            self.assertTrue(PACKAGES._contains_sampled_file_data(
                storage, PACKAGES._canonical_json(metadata) + b"\n"
            ))
            self.assertEqual(rcp["force_update_once"], variant.endswith("+rcp"))

    def test_missing_invalid_and_oversized_mg24_images_rejected(self):
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "missing MG24 image"):
            PACKAGES.create_packages(self.build, self.root / "missing", "v3.0.0-test", "82e0b18",
                                     "v3.0.0-test", self.root / "missing.gbl", "mg24-test-1", 115200,
                                     self.spiffsgen)

        invalid = self.root / "invalid.bin"
        invalid.write_bytes(b"not-a-gbl")
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "must use .gbl suffix"):
            PACKAGES.create_packages(self.build, self.root / "invalid", "v3.0.0-test", "82e0b18",
                                     "v3.0.0-test", invalid, "mg24-test-1", 115200, self.spiffsgen)

        empty = self.root / "empty.gbl"
        empty.write_bytes(b"")
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "empty"):
            PACKAGES.create_packages(self.build, self.root / "empty", "v3.0.0-test", "82e0b18",
                                     "v3.0.0-test", empty, "mg24-test-1", 115200, self.spiffsgen)

        oversized = self.root / "oversized.gbl"
        oversized.write_bytes(b"X" * PACKAGES.RCP_PARTITION_SIZE)
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "too large"):
            PACKAGES.create_packages(self.build, self.root / "oversized", "v3.0.0-test", "82e0b18",
                                     "v3.0.0-test", oversized, "mg24-test-1", 115200, self.spiffsgen)

    def test_checksum_malformed_overlapping_truncated_and_oversized_rejected(self):
        package = self.create(self.root / "invalid")["upgrade"]
        manifest, payload = PACKAGES.read_package(package)

        malformed = self.root / "malformed.dmpkg"
        data = bytearray(package.read_bytes())
        data[0] ^= 1
        malformed.write_bytes(data)
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "magic"):
            PACKAGES.read_package(malformed)

        flash_corrupt = self.root / "flash-corrupt.dmpkg"
        data = bytearray(package.read_bytes())
        _magic, manifest_length = PACKAGES.HEADER.unpack_from(data)
        data[PACKAGES.HEADER.size + manifest_length] ^= 1
        flash_corrupt.write_bytes(data)
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "payload metadata"):
            PACKAGES.read_package(flash_corrupt)

        corrupt = self.root / "corrupt.dmpkg"
        data = bytearray(package.read_bytes())
        data[-1] ^= 1
        corrupt.write_bytes(data)
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "payload metadata|SHA-256 mismatch"):
            PACKAGES.read_package(corrupt)

        truncated = self.root / "truncated.dmpkg"
        truncated.write_bytes(package.read_bytes()[:-1])
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "truncated"):
            PACKAGES.read_package(truncated)

        overlapping = copy.deepcopy(manifest)
        overlapping["flash"]["segments"][1]["flash_offset"] = overlapping["flash"]["segments"][0]["flash_offset"]
        overlap_path = self.root / "overlap.dmpkg"
        overlap_path.write_bytes(PACKAGES._serialise(overlapping, payload))
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "unsafe flash offset|overlapping"):
            PACKAGES.read_package(overlap_path)

        oversized = copy.deepcopy(manifest)
        oversized_length = PACKAGES.RCP_LAYOUT["ota_0"][1] + 1
        oversized_segment = oversized["flash"]["segments"][1]
        required_payload_size = oversized_segment["payload_offset"] + oversized_length
        oversized_payload = payload + b"X" * max(0, required_payload_size - len(payload))
        oversized_segment["length"] = oversized_length
        start = oversized_segment["payload_offset"]
        oversized_segment["sha256"] = PACKAGES._sha256(oversized_payload[start:start + oversized_length])
        oversized_path = self.root / "oversized.dmpkg"
        oversized_path.write_bytes(PACKAGES._serialise(oversized, oversized_payload))
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "partition boundary"):
            PACKAGES.read_package(oversized_path)

    def test_unsupported_partition_layout_rejected(self):
        table = self.build / "partition-table.bin"
        table.write_bytes(partition_table({key: value for key, value in PACKAGES.RCP_LAYOUT.items() if key != "rcp_fw"}))
        with self.assertRaisesRegex(PACKAGES.PackageFormatError, "unsupported Dongle-M v3 partition layout"):
            self.create(self.root / "bad-layout")


if __name__ == "__main__":
    unittest.main()
