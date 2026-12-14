#!/usr/bin/env python3
"""Conservative offline check of two NVS reads; never print unrelated NVS data.

Requires ESP-IDF v5.5.6 nvs_partition_tool/nvs_tool.py. An OK result is only
valid if read immediately before the candidate flash and all documented
partition/encryption and integrity preconditions were independently met.
"""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
from collections import Counter
import struct
import subprocess
import sys


def fail(message):
    raise ValueError(message)


def validate_partition(path):
    data = path.read_bytes()
    if len(data) != 0x1000:
        fail('partition table read must be exactly 0x1000 bytes')
    expected = {'nvs': (1, 2, 0x9000, 0x6000), 'otadata': (1, 0, 0xf000, 0x2000),
                'phy_init': (1, 1, 0x11000, 0x1000), 'ota_0': (0, 16, 0x20000, 0x300000),
                'ota_1': (0, 17, 0x320000, 0x300000), 'web_storage': (1, 130, 0x620000, 0x80000)}
    found = {}
    for pos in range(0, len(data), 32):
        magic, ptype, subtype, offset, size, name, flags = struct.unpack_from('<HBBII16sI', data, pos)
        if magic == 0xebeb:
            if data[pos + 2:pos + 16] != b'\xff' * 14 or data[pos + 16:pos + 32] != hashlib.md5(data[:pos]).digest():
                fail('partition table checksum mismatch')
            break
        if magic == 0xffff:
            fail('partition table checksum missing')
        if magic != 0x50aa or flags != 0:
            fail('unexpected partition entry or encryption flags')
        name = name.split(b'\0', 1)[0].decode('ascii')
        if name in found:
            fail('duplicate partition name')
        found[name] = (ptype, subtype, offset, size)
    if found != expected:
        fail('partition layout differs from the public Dongle-M layout')


# Pinned parser files from ESP-IDF v5.5.6; the checker reports warnings on
# stdout and exits zero for some corruption, so validate its identity and output.
PARSER_HASHES = {
    "nvs_tool.py": "86207c465021e8f68b7a9b951926943c3980f5aecdca6f2f30638d7d6d68bea7",
    "nvs_parser.py": "621bdbf0ac60e34ae190f63be10f0f1a4dd4d18c25ebab0cf56ff53a6f2b6c2c",
    "nvs_check.py": "8e427b0245c4dff41e8923cbab09c2d6618d953636c51cb6add722500c50b66a",
    "nvs_logger.py": "04ef6dc555f8a467e1bfc8adf43a03394bdb170e7150f8f6d7201745080691ec",
}


def validate_parser(tool):
    if tool.name != "nvs_tool.py":
        fail("expected pinned nvs_tool.py")
    for name, expected in PARSER_HASHES.items():
        if hashlib.sha256((tool.parent / name).read_bytes()).hexdigest() != expected:
            fail("NVS parser does not match the pinned ESP-IDF tools")


def validate_structure(pages, snapshot):
    if not isinstance(pages, list) or len(pages) != 6:
        fail("invalid NVS page count")
    expected_lines = []
    indices = set()
    namespaces = {}
    used = set()
    active = empty = 0
    for number, page in enumerate(pages):
        if page.get("start_address") != number * 4096:
            fail("unexpected NVS page address")
        header = page["header"]
        state = header["status"]
        raw = snapshot[number * 4096:(number + 1) * 4096]
        bitmap = base64.b64decode(page["raw_entry_state_bitmap"], validate=True)
        if bitmap != raw[32:64] or len(bitmap) != 32:
            fail("inconsistent NVS entry bitmap")
        states = [(bitmap[i // 4] >> (2 * (i % 4))) & 3 for i in range(126)]
        if 1 in states:
            fail("invalid NVS entry state")
        if state == "Empty":
            if raw != b"\xff" * 4096 or not page["is_empty"]:
                fail("inconsistent empty NVS page")
            empty += 1
            expected_lines.append("Page Empty")
            continue
        if state not in ("Active", "Full") or page["is_empty"]:
            fail("invalid, corrupted or transitional NVS page")
        if state == "Active":
            active += 1
        page_index = header["page_index"]
        if page_index in indices or header["version"] not in (1, 2):
            fail("ambiguous NVS page sequence or version")
        indices.add(page_index)
        if header["crc"]["original"] != header["crc"]["computed"]:
            fail("NVS page header CRC mismatch")
        expected_lines.append(f"Page no. {page_index}  CRC32: OK")
        covered = set()
        for entry in page["entries"]:
            index = entry["index"]
            if not isinstance(index, int) or not 0 <= index < 126:
                fail("invalid NVS entry index")
            for part in [entry] + entry["children"]:
                part_index = part["index"]
                if not isinstance(part_index, int) or not 0 <= part_index < 126 or part_index in covered:
                    fail("ambiguous NVS entry coverage")
                covered.add(part_index)
                if part["state"] != {0: "Erased", 2: "Written", 3: "Empty"}.get(states[part_index]):
                    fail("inconsistent NVS child state")
            state_code = states[index]
            if entry["state"] != {0: "Erased", 2: "Written", 3: "Empty"}.get(state_code):
                fail("inconsistent NVS entry state")
            if state_code != 2:
                continue
            meta = entry["metadata"]
            span = meta["span"]
            if entry["is_empty"] or not isinstance(span, int) or not 1 <= span <= 126 - index:
                fail("invalid NVS written entry")
            if meta["crc"]["original"] != meta["crc"]["computed"]:
                fail("NVS entry CRC mismatch")
            children = entry["children"]
            if len(children) != span - 1 or any(states[index + i] != 2 for i in range(1, span)):
                fail("inconsistent NVS entry span")
            if span > 1 and meta["crc"]["data_original"] != meta["crc"]["data_computed"]:
                fail("NVS entry data CRC mismatch")
            namespace = meta["namespace"]
            if namespace == 0:
                name = entry["key"]
                value = entry["data"]["value"]
                if meta["type"] != "uint8_t" or not isinstance(value, int) or not 1 <= value <= 254 or not isinstance(name, str) or not re.fullmatch(r"[ -~]{1,15}", name):
                    fail("invalid NVS namespace")
                if value in namespaces or name in namespaces.values():
                    fail("duplicate NVS namespace")
                namespaces[value] = name
            else:
                used.add(namespace)
        if len(covered) != 126:
            fail("incomplete NVS entry coverage")
    if active != 1 or not empty or not indices:
        fail("invalid or ambiguous NVS page layout")
    if not used.issubset(namespaces):
        fail("undefined NVS namespace")
    for index in sorted(set(namespaces) - used):
        expected_lines.append(f"Found unused namespace. Namespace index: {index:03d} [{namespaces[index]}]")
    return Counter(expected_lines)


def inspect(tool, first, second):
    if first.resolve() == second.resolve():
        fail('two distinct NVS read files are required')
    a, b = first.read_bytes(), second.read_bytes()
    if len(a) != 0x6000 or a != b:
        fail('NVS reads must both be 0x6000 bytes and byte-identical')
    if a == b'\xff' * len(a):
        fail('erased/uninitialized NVS cannot establish current state')
    validate_parser(tool)
    command = [sys.executable, str(tool), str(first)]
    full = subprocess.run(command + ['-f', 'json'], capture_output=True, text=True, check=True, timeout=60)
    if full.stderr:
        fail('NVS parser reported an error')
    structured = json.loads(full.stdout)
    expected = validate_structure(structured['pages'], a)
    checked = subprocess.run(command + ['-i', '-d', 'none', '--color', 'never'], capture_output=True, text=True, check=True, timeout=60)
    if checked.stderr:
        fail('NVS integrity checker reported an error')
    lines = Counter(' '.join(line.split()) for line in checked.stdout.splitlines() if line.strip())
    expected = Counter({' '.join(line.split()): count for line, count in expected.items()})
    if lines != expected:
        fail('NVS integrity checker reported a warning, error, or unexpected output')
    parsed = subprocess.run(command + ['-f', 'json', '-d', 'minimal'], capture_output=True, text=True, check=True, timeout=60)
    if parsed.stderr:
        fail('NVS parser reported an error')
    entries = json.loads(parsed.stdout)
    if not isinstance(entries, list):
        fail('unexpected NVS parser output')
    def get(namespace, key):
        found = [x for x in entries if x.get('namespace') == namespace and x.get('key') == key]
        if len(found) > 1:
            fail(f'ambiguous or multi-chunk {namespace}:{key}; review offline')
        if not found:
            return None
        if found[0].get('encoding') not in ('blob_data', 'blob') or found[0].get('state') != 'Written':
            fail(f'unexpected encoding for {namespace}:{key}')
        return base64.b64decode(found[0]['data'], validate=True)
    fi = get('dongle_m_rcp_fi', 'state')
    if fi is not None:
        if len(fi) != 80:
            fail('unexpected FI state length')
        schema, scenario, armed, valid, consumed, _ = struct.unpack_from('<IBBBBI', fi)
        if (schema, scenario, armed, valid, consumed) != (1, 0, 0, 0, 0) or fi[12] != 0:
            fail('FI state is not clean and unauthorized')
    manager = get('dongle_m_rcp', 'transaction_v2')
    if manager is not None:
        if len(manager) != 180:
            fail('unexpected manager record length')
        schema, request, phase, attempts, reserved = struct.unpack_from('<IBBBB', manager)
        if schema != 2 or request not in (0, 1) or phase != 5 or attempts > 3 or reserved != 0:
            fail('manager record is unfinished, invalid, or ambiguous')
    return ('absent' if fi is None else 'clean', 'absent' if manager is None else 'complete')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--nvs-tool', required=True, type=Path)
    parser.add_argument('--partition-table', required=True, type=Path)
    parser.add_argument('--confirm-plaintext', action='store_true', help='confirm flash/NVS encryption was independently ruled out')
    parser.add_argument('first', type=Path)
    parser.add_argument('second', type=Path)
    args = parser.parse_args()
    try:
        if not args.confirm_plaintext:
            fail('flash/NVS encryption must be independently ruled out')
        validate_partition(args.partition_table)
        fi, manager = inspect(args.nvs_tool, args.first, args.second)
    except (OSError, ValueError, KeyError, TypeError, IndexError, AttributeError, subprocess.SubprocessError) as exc:
        print(f'STOP: {exc}', file=sys.stderr)
        return 1
    print(f'OFFLINE NVS STATE: FI {fi}; manager {manager}.')
    print('This does not verify flash encryption, partition identity, device identity, or state freshness.')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
