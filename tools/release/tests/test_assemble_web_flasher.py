import hashlib
import importlib.util
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location("assemble", ROOT / "tools/release/assemble_web_flasher.py")
ASSEMBLE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ASSEMBLE)


class WebFlasherAssemblyTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.release = self.root / "release"
        self.release.mkdir()
        self.output = self.root / "dist"
        self.version = "v3.0.0-test"
        self.app_size = 0x300000
        app = bytearray(b"\xff" * self.app_size)
        app[0] = 0xE9
        app[0x100:0x108] = b"APPTEST!"
        web = b"WEBSTORAGE"
        full = bytearray(b"\xff" * 0x6A0000)
        full[0x1000] = 0xE9
        full[0x8000:0x8010] = b"PARTITION-TABLE!"
        full[0x20000:0x20000 + len(app)] = app
        full[0x320000:0x320000 + len(app)] = app
        full[0x620000:0x620000 + len(web)] = web
        upgrade = bytearray(b"\xff" * 0x680000)
        upgrade[:len(app)] = app
        upgrade[0x300000:0x300000 + len(app)] = app
        upgrade[0x600000:0x600000 + len(web)] = web
        self.write_artifact(f"sonoff-dongle-m-otbr-{self.version}.bin", full)
        self.write_artifact(f"sonoff-dongle-m-otbr-{self.version}-upgrade.bin", upgrade)

    def write_artifact(self, name, data):
        path = self.release / name
        path.write_bytes(data)
        sha = hashlib.sha256(data).hexdigest()
        path.with_name(path.name + ".sha256").write_text(f"{sha}  {path.name}\n", encoding="utf-8")

    def test_assembles_only_production_dependencies_and_validates_the_two_image_pair(self):
        manifest = ASSEMBLE.assemble(self.output, self.release, self.version)
        self.assertEqual(manifest["full"]["offset"], 0)
        self.assertEqual(manifest["upgrade"]["offset"], 0x20000)
        self.assertTrue((self.output / "index.html").is_file())
        self.assertIn("./flasher/flasher.js", (self.output / "index.html").read_text())
        self.assertTrue((self.output / "flasher/vendor/esptool-js/bundle.js").is_file())
        self.assertTrue((self.output / "shared/dongle-usb-connection.mjs").is_file())
        self.assertTrue((self.output / "flasher/backup-workflow.mjs").is_file())
        self.assertTrue((self.output / "flasher/flasher-ui-state.mjs").is_file())
        self.assertTrue((self.output / "flasher/rcp-readiness.mjs").is_file())
        self.assertTrue((self.output / "br/backup_crypto.js").is_file())
        self.assertTrue((self.output / "crypto/noble-ciphers/LICENSE").is_file())
        self.assertFalse((self.output / "flasher/tests").exists())
        self.assertFalse(any("qualification" in str(path).lower() for path in self.output.rglob("*")))

    def test_recursive_dependency_validation_rejects_missing_transitive_module(self):
        ASSEMBLE.assemble(self.output, self.release, self.version)
        source = self.output / "flasher/backup-workflow.mjs"
        source.write_text(source.read_text().replace(
            '"../shared/dongle-usb-backup.mjs"', '"../shared/missing-backup.mjs"'), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "missing-backup.mjs"):
            ASSEMBLE.validate_module_graph(self.output)

    def test_rejects_bad_checksum_and_mismatched_full_upgrade_application(self):
        checksum = self.release / f"sonoff-dongle-m-otbr-{self.version}-upgrade.bin.sha256"
        checksum.write_text("0" * 64 + "  invalid.bin\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            ASSEMBLE.assemble(self.output, self.release, self.version)
        self.write_artifact(f"sonoff-dongle-m-otbr-{self.version}-upgrade.bin", b"\xe9" + b"X" * 20)
        with self.assertRaisesRegex(ValueError, "shorter than the stable"):
            ASSEMBLE.assemble(self.output, self.release, self.version)

    def test_assembles_multi_board_manifest_with_dongle_mp10(self):
        app = bytearray(b"\xff" * self.app_size)
        app[0] = 0xE9
        app[0x100:0x108] = b"MP10APP!"
        web = b"WEBSTORAGE"
        mp10_full = bytearray(b"\xff" * 0x6A0000)
        mp10_full[0x0] = 0xE9  # ESP32-S3 bootloader starts at 0x0
        mp10_full[0x8000:0x8010] = b"PARTITION-TABLE!"
        mp10_full[0x20000:0x20000 + len(app)] = app
        mp10_full[0x320000:0x320000 + len(app)] = app
        mp10_full[0x620000:0x620000 + len(web)] = web
        mp10_upgrade = bytearray(b"\xff" * 0x680000)
        mp10_upgrade[:len(app)] = app
        mp10_upgrade[0x300000:0x300000 + len(app)] = app
        mp10_upgrade[0x600000:0x600000 + len(web)] = web
        self.write_artifact(f"sonoff-dongle-mp10-otbr-{self.version}.bin", mp10_full)
        self.write_artifact(f"sonoff-dongle-mp10-otbr-{self.version}-upgrade.bin", mp10_upgrade)

        manifest = ASSEMBLE.assemble(self.output, self.release, self.version)
        self.assertIn("boards", manifest)
        self.assertIn("dongle-m", manifest["boards"])
        self.assertIn("dongle-mp10", manifest["boards"])
        self.assertEqual(manifest["boards"]["dongle-mp10"]["bootloaderOffset"], 0)
        self.assertEqual(manifest["boards"]["dongle-mp10"]["expectedChip"], "ESP32-S3")
        self.assertEqual(manifest["full"], manifest["boards"]["dongle-m"]["full"])

    def test_preserves_legacy_dmpkg_release_discovery(self):
        legacy = self.root / "legacy"
        legacy.mkdir()
        for name in ["full", "upgrade", "full-rcp", "upgrade-rcp"]:
            filename = f"sonoff-dongle-m-otbr-{self.version}-{name}.dmpkg"
            path = legacy / filename
            data = name.encode()
            path.write_bytes(data)
            path.with_name(path.name + ".sha256").write_text(f"{hashlib.sha256(data).hexdigest()}  {path.name}\n")
        manifest = ASSEMBLE.assemble(self.output, legacy, self.version)
        self.assertIn("packages", manifest)
        self.assertIn("full+rcp", manifest["packages"])


if __name__ == "__main__":
    unittest.main()
