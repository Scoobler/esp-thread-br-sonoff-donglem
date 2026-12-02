#!/usr/bin/env python3
"""Fail-closed verification for the private, approved Dongle-M RCP build input."""

import argparse
import hashlib
from pathlib import Path


GBL_HEADER = b"\xeb\x17\xa6\x03"


def verify_firmware(path: Path, expected_size: int, expected_sha256: str) -> str:
    if not path.is_file():
        raise ValueError(f"missing firmware input: {path}")
    if expected_size <= len(GBL_HEADER):
        raise ValueError("expected firmware size is invalid")
    if len(expected_sha256) != 64 or any(char not in "0123456789abcdef" for char in expected_sha256.lower()):
        raise ValueError("expected SHA-256 is invalid")
    data = path.read_bytes()
    if len(data) != expected_size:
        raise ValueError(f"firmware size mismatch: expected {expected_size}, got {len(data)}")
    if not data.startswith(GBL_HEADER):
        raise ValueError("firmware does not begin with the expected Gecko GBL header")
    digest = hashlib.sha256(data).hexdigest()
    if digest.lower() != expected_sha256.lower():
        raise ValueError(f"firmware SHA-256 mismatch: expected {expected_sha256}, got {digest}")
    return f"Verified Dongle-M embedded RCP input: {len(data)} bytes, SHA-256 {digest}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware", required=True, type=Path)
    parser.add_argument("--expected-size", required=True, type=int)
    parser.add_argument("--expected-sha256", required=True)
    args = parser.parse_args()
    try:
        print(verify_firmware(args.firmware, args.expected_size, args.expected_sha256))
    except ValueError as error:
        parser.error(str(error))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
