import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location("merge", ROOT / "tools" / "release" / "merge_dongle_m_image.py")
merge = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(merge)


class MergeImageTests(unittest.TestCase):
    def test_full_image_rejects_a_staged_rcp_payload(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / "build"
            build.mkdir()
            flash_file = build / "app.bin"
            flash_file.write_bytes(b"app")
            (build / "flasher_args.json").write_text(json.dumps({
                "flash_files": {"0x20000": "app.bin"},
                "flash_settings": {"flash_mode": "dio", "flash_freq": "40m", "flash_size": "16MB"},
                "extra_esptool_args": {"chip": "esp32"},
            }))
            output = root / "full.bin"

            def fake_run(_command, check):
                self.assertTrue(check)
                output.write_bytes(b"merged")

            with patch("sys.argv", ["merge_dongle_m_image.py", str(build), "--output", str(output)]), \
                 patch("subprocess.run", side_effect=fake_run) as run:
                self.assertEqual(merge.main(), 0)

            command = run.call_args.args[0]
            self.assertNotIn("rcp_fw", " ".join(command))


if __name__ == "__main__":
    unittest.main()
