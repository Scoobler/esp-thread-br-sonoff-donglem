import importlib.util
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from zlib import crc32

ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location('inspect_stage6d_nvs', ROOT / 'tools/release/inspect_stage6d_nvs.py')
inspector = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(inspector)
TOOL = Path(os.environ.get('STAGE6D_NVS_TOOL', ROOT / 'artifacts/stage6d-fault-hold-dc5583e3/package/nvs-tool/nvs_tool.py'))
GENERATOR = Path(os.environ.get('STAGE6D_NVS_GENERATOR', '/tmp/codex-esp-idf-v5.5.6/components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py'))


@unittest.skipUnless(TOOL.is_file() and GENERATOR.is_file(), 'requires pinned NVS parser and ESP-IDF fixture generator')
class InspectorTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.directory = Path(self.tmp.name)
        self.fi = bytearray(80)
        struct.pack_into('<I', self.fi, 0, 1)
        self.manager = bytearray(180)
        struct.pack_into('<IBBBB', self.manager, 0, 2, 1, 5, 1, 0)

    def snapshot(self, fi=None, manager=None, layout=True):
        fi = self.fi if fi is None else fi
        manager = self.manager if manager is None else manager
        lines = ['key,type,encoding,value', 'unused_one,namespace,,', 'unused_two,namespace,,',
                 'dongle_m_rcp_fi,namespace,,', f'state,data,hex2bin,{fi.hex()}',
                 'dongle_m_rcp,namespace,,', f'transaction_v2,data,hex2bin,{manager.hex()}']
        csv = self.directory / 'fixture.csv'
        image = self.directory / 'generated.bin'
        csv.write_text('\n'.join(lines) + '\n')
        subprocess.run([sys.executable, str(GENERATOR), 'generate', str(csv), str(image), '0x6000'], check=True, capture_output=True)
        data = bytearray(image.read_bytes())
        if layout:
            active = bytearray(data[:4096])
            struct.pack_into('<I', active, 4, 2)
            struct.pack_into('<I', active, 28, crc32(active[4:28], 0xffffffff))
            def full(index):
                page = bytearray(b'\xff' * 4096)
                page[:32] = active[:32]
                struct.pack_into('<II', page, 0, 0xfffffffc, index)
                struct.pack_into('<I', page, 28, crc32(page[4:28], 0xffffffff))
                page[32:64] = b'\x00' * 31 + b'\xf0'
                for n in range(126): page[64 + n * 32] = 0
                return page
            data = b''.join([full(0), full(1), active, b'\xff' * 4096, full(3), full(4)])
        first, second = self.directory / 'a.bin', self.directory / 'b.bin'
        first.write_bytes(data); second.write_bytes(data)
        return first, second

    def inspect(self, pair):
        return inspector.inspect(TOOL, *pair)

    def test_observed_layout_and_two_unused_namespaces(self):
        self.assertEqual(self.inspect(self.snapshot()), ('clean', 'complete'))

    def test_corrupted_or_invalid_page_with_valid_header_crc_is_rejected(self):
        for state in (0, 0xfffffffa, 0xfffffff8):
            with self.subTest(state=state):
                pair = self.snapshot()
                for path in pair:
                    data = bytearray(path.read_bytes()); struct.pack_into('<I', data, 0, state); path.write_bytes(data)
                with self.assertRaises(ValueError): self.inspect(pair)

    def test_unknown_checker_warning_is_rejected(self):
        pair = self.snapshot()
        original = subprocess.run
        def run(*args, **kwargs):
            result = original(*args, **kwargs)
            if '-i' in args[0]: result.stdout += 'Unknown new warning\n'
            return result
        with mock.patch.object(inspector.subprocess, 'run', side_effect=run):
            with self.assertRaises(ValueError): self.inspect(pair)

    def test_unsafe_authorization_and_pending_transaction_rejected(self):
        fi = bytearray(self.fi); fi[6] = 1
        with self.assertRaises(ValueError): self.inspect(self.snapshot(fi=fi))
        manager = bytearray(self.manager); manager[5] = 1
        with self.assertRaises(ValueError): self.inspect(self.snapshot(manager=manager))

    def test_partition_layout_and_checksum_required(self):
        table = bytearray()
        for name, ptype, subtype, address, size in [
            ('nvs', 1, 2, 0x9000, 0x6000), ('otadata', 1, 0, 0xf000, 0x2000),
            ('phy_init', 1, 1, 0x11000, 0x1000), ('ota_0', 0, 16, 0x20000, 0x300000),
            ('ota_1', 0, 17, 0x320000, 0x300000), ('web_storage', 1, 130, 0x620000, 0x80000),
        ]:
            table += struct.pack('<HBBII16sI', 0x50aa, ptype, subtype, address, size, name.encode(), 0)
        table += b'\xeb\xeb' + b'\xff' * 14 + hashlib.md5(table).digest()
        table = table.ljust(4096, b'\xff')
        path = self.directory / 'partition.bin'; path.write_bytes(table)
        inspector.validate_partition(path)
        table[8] ^= 1; path.write_bytes(table)
        with self.assertRaises(ValueError): inspector.validate_partition(path)

    def test_unpinned_parser_is_rejected(self):
        pair = self.snapshot()
        with mock.patch.dict(inspector.PARSER_HASHES, {'nvs_parser.py': '0' * 64}):
            with self.assertRaises(ValueError): self.inspect(pair)

    def test_cli_requires_encryption_confirmation(self):
        result = subprocess.run([sys.executable, str(SPEC.origin), '--nvs-tool', str(TOOL),
                                 '--partition-table', 'unused', 'a', 'b'], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('encryption must be independently ruled out', result.stderr)

    def test_snapshot_mismatch_and_invalid_entry_state_rejected(self):
        pair = self.snapshot(); data = bytearray(pair[1].read_bytes()); data[-1] ^= 1; pair[1].write_bytes(data)
        with self.assertRaises(ValueError): self.inspect(pair)
        pair = self.snapshot()
        for path in pair:
            data = bytearray(path.read_bytes()); data[32] |= 1; path.write_bytes(data)
        with self.assertRaises(ValueError): self.inspect(pair)


if __name__ == '__main__':
    unittest.main()
