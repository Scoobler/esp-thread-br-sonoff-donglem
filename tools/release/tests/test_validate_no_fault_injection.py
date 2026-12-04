import importlib.util
import tempfile
import unittest
from pathlib import Path

MODULE_PATH = Path(__file__).resolve().parents[1] / "validate_no_fault_injection.py"
spec = importlib.util.spec_from_file_location("validate_no_fault_injection", MODULE_PATH)
validator = importlib.util.module_from_spec(spec)
spec.loader.exec_module(validator)


class ProductionGuardTest(unittest.TestCase):
    def test_release_workflow_calls_guard_before_packaging(self):
        workflow = (MODULE_PATH.parents[2] / ".github/workflows/build_dongle_m.yml").read_text(encoding="utf-8")
        guard = 'python3 tools/release/validate_no_fault_injection.py "${generated_sdkconfig}"'
        self.assertIn(guard, workflow)
        self.assertLess(workflow.index(guard), workflow.index("- name: Create merged flash image"))

    def test_only_explicit_false_is_accepted(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sdkconfig.json"
            for contents, valid in [
                ('{"ESP_BR_DONGLE_M_RCP_FAULT_INJECTION": false}', True),
                ('{"ESP_BR_DONGLE_M_RCP_FAULT_INJECTION": true}', False),
                ('{"ESP_BR_DONGLE_M_RCP_FAULT_INJECTION": 0}', False),
                ('{"ESP_BR_DONGLE_M_RCP_FAULT_INJECTION": "false"}', False),
                ('{}', False), ('null', False), ('{', False),
            ]:
                with self.subTest(contents=contents):
                    path.write_text(contents, encoding="utf-8")
                    if valid:
                        validator.validate(path)
                    else:
                        with self.assertRaises(ValueError):
                            validator.validate(path)
            path.unlink()
            with self.assertRaises(ValueError):
                validator.validate(path)


if __name__ == "__main__":
    unittest.main()
