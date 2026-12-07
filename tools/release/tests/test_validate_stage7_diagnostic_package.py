import importlib.util
import tempfile
import unittest
import zipfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SCRIPT = ROOT / "tools/release/validate_stage7_diagnostic_package.py"
SPEC = importlib.util.spec_from_file_location("stage7_package", SCRIPT)
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class Stage7PackageTests(unittest.TestCase):
    def archive(self, extra):
        temp = tempfile.NamedTemporaryFile(suffix=".zip", delete=False)
        temp.close()
        with zipfile.ZipFile(temp.name, "w") as archive:
            archive.writestr(MODULE.DIAGNOSTIC, '<script type="module" src="./stage7.mjs"></script>')
            archive.writestr(".local/usb-diagnostic/stage7.mjs", "import '../x.mjs';")
            for name, contents in extra.items():
                archive.writestr(name, contents)
        return Path(temp.name)

    def test_package_walks_relative_module_dependency_graph(self):
        path = self.archive({".local/x.mjs": "import '../components/esp_br_settings/crypto/aes.js';",
                             "components/esp_br_settings/crypto/aes.js": "export const ok = true;"})
        try:
            self.assertEqual(MODULE.validate(path), 4)
        finally:
            path.unlink()

    def test_missing_crypto_at_expected_component_root_is_detected(self):
        path = self.archive({".local/x.mjs": "import '../components/esp_br_settings/crypto/aes.js';",
                             "components/esp_br_settings/web/crypto/aes.js": "export const ok = true;"})
        try:
            with self.assertRaisesRegex(ValueError, "components/esp_br_settings/crypto/aes.js"):
                MODULE.validate(path)
        finally:
            path.unlink()

    def test_dependency_cannot_escape_package_root(self):
        path = self.archive({".local/x.mjs": "import '../../../outside.mjs';"})
        try:
            with self.assertRaisesRegex(ValueError, "escapes package root"):
                MODULE.validate(path)
        finally:
            path.unlink()

    def test_documentation_comments_do_not_create_false_dependencies(self):
        path = self.archive({".local/x.mjs": "/* import { x } from '@noble/hashes/utils.js'; */\nexport const ok = true;"})
        try:
            self.assertEqual(MODULE.validate(path), 3)
        finally:
            path.unlink()


if __name__ == "__main__":
    unittest.main()
