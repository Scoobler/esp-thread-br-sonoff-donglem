#!/usr/bin/env python3
"""Create deterministic, offline Dongle-M v3 multi-segment firmware packages.

The DMPKG1 container is intentionally independent of the browser flasher. It
contains canonical JSON metadata followed by embedded payloads. The MG24 image
is an embedded package payload, not an ESP32 flash segment. The Dongle-M host
consumes it locally for bounded recovery; only +RCP packages authorize an
eligible optional upgrade.
"""

import argparse
import hashlib
import json
import os
import subprocess
import struct
import sys
import tempfile
from pathlib import Path


MAGIC = b"DMPKG1\0\0"
HEADER = struct.Struct("<8sI")
SCHEMA_VERSION = 1
MAX_MANIFEST_SIZE = 64 * 1024
PARTITION_MAGIC = 0x50AA

APP0 = 0x20000
APP1 = 0x320000
WEB = 0x620000
RCP_STORAGE = 0x6A0000
RCP_PARTITION_SIZE = 0xA0000
RCP_METADATA_PATH = "dongle_rcp/metadata.json"
RCP_IMAGE_PATH = "dongle_rcp/mg24.gbl"

RCP_LAYOUT = {
    "nvs": (0x9000, 0x6000),
    "otadata": (0xF000, 0x2000),
    "phy_init": (0x11000, 0x1000),
    "ota_0": (APP0, 0x300000),
    "ota_1": (APP1, 0x300000),
    "web_storage": (WEB, 0x80000),
    "rcp_fw": (RCP_STORAGE, RCP_PARTITION_SIZE),
}

FLASH_SEGMENT_LIMITS = {
    "bootloader": (0x1000, 0x7000),
    "partition_table": (0x8000, 0x1000),
    "ota_0": RCP_LAYOUT["ota_0"],
    "ota_1": RCP_LAYOUT["ota_1"],
    "web_storage": RCP_LAYOUT["web_storage"],
    "rcp_fw": RCP_LAYOUT["rcp_fw"],
}
PROTECTED_PARTITIONS = tuple(RCP_LAYOUT[name] for name in ("nvs", "otadata", "phy_init"))
VARIANTS = {
    "full": (True, False),
    "upgrade": (False, False),
    "full+rcp": (True, True),
    "upgrade+rcp": (False, True),
}


class PackageFormatError(ValueError):
    """Raised when an input layout or DMPKG1 container is unsafe or invalid."""


def _canonical_json(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")


def _sha256(data):
    return hashlib.sha256(data).hexdigest()


def _contains_sampled_file_data(image, data):
    """Check sampled data while allowing SPIFFS page metadata between chunks."""
    if not data:
        return False
    sample_size = min(16, len(data))
    for offset in range(0, len(data), 64):
        sample = data[offset:offset + sample_size]
        if image.find(sample) >= 0:
            continue
        # SPIFFS can place a page header between two otherwise contiguous
        # pieces of a file. Verify both sides independently rather than
        # treating the serialized image as a flat file.
        if not any(image.find(sample[:split]) >= 0 and image.find(sample[split:]) >= 0
                   for split in range(1, len(sample))):
            return False
    return True


def _find_spiffsgen(spiffsgen_path=None):
    candidates = []
    if spiffsgen_path:
        candidates.append(Path(spiffsgen_path))
    idf_path = os.environ.get("IDF_PATH")
    if idf_path:
        candidates.append(Path(idf_path) / "components/spiffs/spiffsgen.py")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise PackageFormatError("ESP-IDF spiffsgen.py is required to create rcp_fw")


def _validate_rcp_input(path):
    path = Path(path)
    if not path.is_file():
        raise PackageFormatError(f"missing MG24 image: {path}")
    if path.suffix.lower() != ".gbl":
        raise PackageFormatError(f"MG24 image must use .gbl suffix: {path}")
    image = path.read_bytes()
    if not image:
        raise PackageFormatError("MG24 image is empty")
    # SPIFFS metadata and index pages need space in addition to the file.
    if len(image) >= RCP_PARTITION_SIZE:
        raise PackageFormatError("MG24 image is too large for rcp_fw SPIFFS")
    return image


def _update_id(release_id, source_id, esp32_version, rcp_sha256, forced):
    identity = {
        "schema_version": SCHEMA_VERSION,
        "release_id": release_id,
        "source_id": source_id,
        "esp32_firmware_version": esp32_version,
        "mg24_image_sha256": rcp_sha256,
        "forced_update": forced,
    }
    policy = "forced" if forced else "normal"
    return f"dongle-rcp-{policy}-{_sha256(_canonical_json(identity))[:20]}"


def parse_partition_table(table):
    found = {}
    for position in range(0, len(table) - 31, 32):
        magic, _ptype, _subtype, offset, size, name, _flags = struct.unpack_from("<HBBII16sI", table, position)
        if magic in (0xFFFF, 0xEBEB):
            break
        if magic != PARTITION_MAGIC:
            raise PackageFormatError(f"unexpected partition-table entry at {position:#x}: {magic:#x}")
        label = name.split(b"\x00", 1)[0].decode("ascii")
        if label in found:
            raise PackageFormatError(f"duplicate partition-table label: {label}")
        found[label] = (offset, size)
    return found


def validate_partition_table(path):
    found = parse_partition_table(path.read_bytes())
    if found != RCP_LAYOUT:
        raise PackageFormatError(f"unsupported Dongle-M v3 partition layout: {found!r}")
    return found


def _load_build_files(build_dir):
    metadata_path = build_dir / "flasher_args.json"
    try:
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
        flash_files = {int(address, 0): build_dir / name for address, name in metadata["flash_files"].items()}
    except (KeyError, ValueError, OSError) as error:
        raise PackageFormatError(f"invalid ESP-IDF flash metadata: {metadata_path}") from error
    for address, path in flash_files.items():
        if not path.is_file():
            raise PackageFormatError(f"missing flash file at {address:#x}: {path}")
    required = {0x1000: "bootloader", 0x8000: "partition table", APP0: "application", WEB: "web storage"}
    for address, purpose in required.items():
        if address not in flash_files:
            raise PackageFormatError(f"missing {purpose} at {address:#x}")
    validate_partition_table(flash_files[0x8000])
    return flash_files


def _validate_flash_segment(segment, payload, destructive):
    role = segment.get("role")
    if role not in FLASH_SEGMENT_LIMITS:
        raise PackageFormatError(f"unsupported flash segment role: {role!r}")
    expected_offset, maximum_size = FLASH_SEGMENT_LIMITS[role]
    if segment.get("flash_offset") != expected_offset:
        raise PackageFormatError(f"{role} has unsafe flash offset")
    if not 0 < segment.get("length", 0) <= maximum_size:
        raise PackageFormatError(f"{role} exceeds its partition boundary")
    if segment.get("length") != len(payload) or segment.get("sha256") != _sha256(payload):
        raise PackageFormatError(f"{role} payload metadata does not match its data")
    if role == "rcp_fw" and len(payload) != RCP_PARTITION_SIZE:
        raise PackageFormatError("rcp_fw must occupy the complete 640 KiB SPIFFS partition")
    if not destructive:
        start = expected_offset
        end = start + len(payload)
        for protected_start, protected_length in PROTECTED_PARTITIONS:
            protected_end = protected_start + protected_length
            if start < protected_end and protected_start < end:
                raise PackageFormatError(f"upgrade segment {role} overlaps persistent state")


def _required_roles(variant):
    return (
        ("bootloader", "partition_table", "ota_0", "web_storage", "rcp_fw")
        if variant.startswith("full")
        else ("partition_table", "ota_0", "ota_1", "web_storage", "rcp_fw")
    )


def _package_id(variant, release_id, source_id, esp32_version, rcp_sha256, forced):
    update_id = _update_id(release_id, source_id, esp32_version, rcp_sha256, forced)
    return f"dmpkg1-{variant.replace('+', '-')}-{_sha256(update_id.encode())[:20]}"


def _serialise(manifest, payload):
    manifest_bytes = _canonical_json(manifest)
    if len(manifest_bytes) > MAX_MANIFEST_SIZE:
        raise PackageFormatError("manifest is too large")
    return HEADER.pack(MAGIC, len(manifest_bytes)) + manifest_bytes + payload


def _rcp_storage_metadata(package_id, update_id, forced, rcp_version, rcp_baud, rcp_image):
    return {
        "schema_version": SCHEMA_VERSION,
        "package_id": package_id,
        "update_id": update_id,
        "forced_update": forced,
        "firmware_version": rcp_version,
        "expected_uart_baud": rcp_baud,
        "image_path": "/" + RCP_IMAGE_PATH,
        "image_length": len(rcp_image),
        "image_sha256": _sha256(rcp_image),
    }


def _create_rcp_storage_image(spiffsgen, package_id, update_id, forced, rcp_version, rcp_baud, rcp_image):
    metadata = _rcp_storage_metadata(package_id, update_id, forced, rcp_version, rcp_baud, rcp_image)
    metadata_bytes = _canonical_json(metadata) + b"\n"
    with tempfile.TemporaryDirectory(prefix="dongle-m-rcp-") as temporary:
        root = Path(temporary)
        storage_dir = root / "dongle_rcp"
        storage_dir.mkdir()
        (storage_dir / "metadata.json").write_bytes(metadata_bytes)
        (storage_dir / "mg24.gbl").write_bytes(rcp_image)
        output = root / "rcp_fw.bin"
        try:
            subprocess.run(
                [sys.executable, str(spiffsgen), hex(RCP_PARTITION_SIZE), str(root), str(output)],
                check=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
        except (OSError, subprocess.CalledProcessError) as error:
            raise PackageFormatError("failed to create rcp_fw SPIFFS image") from error
        image = output.read_bytes()
    if len(image) != RCP_PARTITION_SIZE:
        raise PackageFormatError("rcp_fw SPIFFS image has the wrong size")
    if RCP_METADATA_PATH.encode() not in image or RCP_IMAGE_PATH.encode() not in image:
        raise PackageFormatError("rcp_fw SPIFFS image is missing expected file entries")
    if not _contains_sampled_file_data(image, metadata_bytes) or not _contains_sampled_file_data(image, rcp_image):
        raise PackageFormatError("rcp_fw SPIFFS image is missing expected file data")
    return image


def _build_variant(variant, files, rcp_image, spiffsgen, release_id, source_id, esp32_version, rcp_version, rcp_baud):
    destructive, forced = VARIANTS[variant]
    rcp_sha256 = _sha256(rcp_image)
    update_id = _update_id(release_id, source_id, esp32_version, rcp_sha256, forced)
    package_id = _package_id(variant, release_id, source_id, esp32_version, rcp_sha256, forced)
    rcp_storage = _create_rcp_storage_image(
        spiffsgen, package_id, update_id, forced, rcp_version, rcp_baud, rcp_image
    )
    source_by_role = {
        "bootloader": files[0x1000].read_bytes(),
        "partition_table": files[0x8000].read_bytes(),
        "ota_0": files[APP0].read_bytes(),
        "ota_1": files[APP0].read_bytes(),
        "web_storage": files[WEB].read_bytes(),
        "rcp_fw": rcp_storage,
    }
    payload = bytearray()
    segments = []
    for role in _required_roles(variant):
        data = source_by_role[role]
        offset, _limit = FLASH_SEGMENT_LIMITS[role]
        segment = {
            "role": role,
            "flash_offset": offset,
            "payload_offset": len(payload),
            "length": len(data),
            "sha256": _sha256(data),
        }
        _validate_flash_segment(segment, data, destructive)
        segments.append(segment)
        payload.extend(data)

    manifest = {
        "schema_version": SCHEMA_VERSION,
        "package_id": package_id,
        "variant": variant,
        "release_identity": release_id,
        "source_identity": source_id,
        "esp32": {"firmware_version": esp32_version},
        "flash": {"destructive": destructive, "partition_layout": "dongle-m-v3-rcp", "segments": segments},
        "rcp": {
            "update_id": update_id,
            "firmware_version": rcp_version,
            "expected_uart_baud": rcp_baud,
            "image_sha256": rcp_sha256,
            "image_path": "/" + RCP_IMAGE_PATH,
            "image_length": len(rcp_image),
            "storage_path": "/" + RCP_METADATA_PATH.rsplit("/", 1)[0],
            "storage_image_sha256": _sha256(rcp_storage),
            "storage_image_length": len(rcp_storage),
            "normal_update_trigger": "both_baud_probes_fail",
            "force_update_once": forced,
        },
    }
    return _serialise(manifest, bytes(payload))


def read_package(path):
    data = path.read_bytes()
    if len(data) < HEADER.size:
        raise PackageFormatError("truncated package header")
    magic, manifest_length = HEADER.unpack_from(data)
    if magic != MAGIC:
        raise PackageFormatError("unsupported package magic")
    if manifest_length == 0 or manifest_length > MAX_MANIFEST_SIZE or len(data) < HEADER.size + manifest_length:
        raise PackageFormatError("truncated or oversized package manifest")
    try:
        manifest = json.loads(data[HEADER.size:HEADER.size + manifest_length].decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise PackageFormatError("invalid package manifest") from error
    payload = data[HEADER.size + manifest_length:]
    validate_package(manifest, payload)
    return manifest, payload


def _slice_payload(payload, offset, length, description):
    if not isinstance(offset, int) or not isinstance(length, int) or offset < 0 or length <= 0 or offset + length > len(payload):
        raise PackageFormatError(f"truncated {description} payload")
    return payload[offset:offset + length]


def validate_package(manifest, payload):
    if not isinstance(manifest, dict) or manifest.get("schema_version") != SCHEMA_VERSION:
        raise PackageFormatError("unsupported package schema")
    for field in ("package_id", "release_identity", "source_identity"):
        if not isinstance(manifest.get(field), str) or not manifest[field]:
            raise PackageFormatError(f"invalid package {field}")
    variant = manifest.get("variant")
    if variant not in VARIANTS:
        raise PackageFormatError("unsupported package variant")
    destructive, forced = VARIANTS[variant]
    flash = manifest.get("flash")
    rcp = manifest.get("rcp")
    esp32 = manifest.get("esp32")
    if (not isinstance(flash, dict) or not isinstance(rcp, dict) or not isinstance(esp32, dict) or
            not isinstance(esp32.get("firmware_version"), str) or not esp32["firmware_version"] or
            flash.get("destructive") is not destructive):
        raise PackageFormatError("invalid package policy")
    if flash.get("partition_layout") != "dongle-m-v3-rcp" or rcp.get("force_update_once") is not forced:
        raise PackageFormatError("invalid layout or forced-update policy")
    if (rcp.get("normal_update_trigger") != "both_baud_probes_fail" or
            not isinstance(rcp.get("expected_uart_baud"), int) or rcp["expected_uart_baud"] <= 0 or
            not isinstance(rcp.get("firmware_version"), str) or not rcp["firmware_version"] or
            not isinstance(rcp.get("image_sha256"), str)):
        raise PackageFormatError("invalid RCP update metadata")

    if not isinstance(rcp.get("update_id"), str) or not rcp["update_id"]:
        raise PackageFormatError("invalid RCP update identifier")
    expected_update_id = _update_id(manifest["release_identity"], manifest["source_identity"],
                                    esp32["firmware_version"], rcp["image_sha256"], forced)
    if rcp["update_id"] != expected_update_id:
        raise PackageFormatError("RCP update identifier does not match its reproducible identity")
    expected_id = _package_id(variant, manifest["release_identity"], manifest["source_identity"],
                              esp32["firmware_version"], rcp.get("image_sha256"), forced)
    if manifest.get("package_id") != expected_id:
        raise PackageFormatError("package identifier does not match its reproducible identity")

    segments = flash.get("segments")
    if (not isinstance(segments, list) or not all(isinstance(segment, dict) for segment in segments) or
            tuple(segment.get("role") for segment in segments) != _required_roles(variant)):
        raise PackageFormatError("invalid package flash segment set")
    occupied_flash = []
    occupied_payload = []
    for segment in segments:
        data = _slice_payload(payload, segment.get("payload_offset"), segment.get("length"), segment.get("role", "flash"))
        _validate_flash_segment(segment, data, destructive)
        start = segment["flash_offset"]
        end = start + segment["length"]
        payload_start = segment["payload_offset"]
        payload_end = payload_start + segment["length"]
        for other_start, other_end in occupied_flash:
            if start < other_end and other_start < end:
                raise PackageFormatError("overlapping flash segments")
        for other_start, other_end in occupied_payload:
            if payload_start < other_end and other_start < payload_end:
                raise PackageFormatError("overlapping embedded payloads")
        occupied_flash.append((start, end))
        occupied_payload.append((payload_start, payload_end))

    rcp_segment = next(segment for segment in segments if segment["role"] == "rcp_fw")
    rcp_storage = _slice_payload(payload, rcp_segment["payload_offset"], rcp_segment["length"], "rcp_fw")
    if len(rcp_storage) != RCP_PARTITION_SIZE or rcp.get("storage_image_length") != len(rcp_storage):
        raise PackageFormatError("invalid rcp_fw SPIFFS image length")
    if rcp.get("storage_image_sha256") != _sha256(rcp_storage):
        raise PackageFormatError("rcp_fw SPIFFS image SHA-256 mismatch")
    if not isinstance(rcp.get("image_path"), str) or not isinstance(rcp.get("storage_path"), str):
        raise PackageFormatError("invalid RCP storage paths")
    if rcp["image_path"].encode() not in rcp_storage or RCP_METADATA_PATH.encode() not in rcp_storage:
        raise PackageFormatError("rcp_fw SPIFFS image is missing expected file entries")
    if not isinstance(rcp.get("image_length"), int) or rcp["image_length"] <= 0:
        raise PackageFormatError("invalid MG24 image length")
    if not isinstance(rcp.get("image_sha256"), str) or len(rcp["image_sha256"]) != 64:
        raise PackageFormatError("invalid MG24 image SHA-256")
    expected_storage_metadata = _rcp_storage_metadata(
        manifest["package_id"], rcp["update_id"], forced, rcp["firmware_version"],
        rcp["expected_uart_baud"], b"X" * rcp["image_length"]
    )
    expected_storage_metadata["image_sha256"] = rcp["image_sha256"]
    expected_metadata_bytes = _canonical_json(expected_storage_metadata) + b"\n"
    if not _contains_sampled_file_data(rcp_storage, expected_metadata_bytes):
        raise PackageFormatError("rcp_fw metadata is missing the MG24 image SHA-256")


def create_packages(build_dir, output_dir, release_id, source_id, esp32_version, rcp_image_path, rcp_version, rcp_baud,
                    spiffsgen_path=None, variants=VARIANTS):
    if not release_id or not source_id or not esp32_version or not rcp_version:
        raise PackageFormatError("release, source, ESP32, and MG24 identities are required")
    if rcp_baud <= 0:
        raise PackageFormatError("MG24 UART baud must be positive")
    files = _load_build_files(Path(build_dir))
    rcp_image = _validate_rcp_input(rcp_image_path)
    spiffsgen = _find_spiffsgen(spiffsgen_path)
    output_dir = Path(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    outputs = {}
    for variant in variants:
        if variant not in VARIANTS:
            raise PackageFormatError(f"unsupported package variant: {variant}")
        data = _build_variant(variant, files, rcp_image, spiffsgen, release_id, source_id,
                              esp32_version, rcp_version, rcp_baud)
        path = output_dir / f"dongle-m-{variant.replace('+', '-')}.dmpkg"
        path.write_bytes(data)
        path.with_name(path.name + ".sha256").write_text(f"{_sha256(data)}  {path.name}\n", encoding="utf-8")
        read_package(path)
        outputs[variant] = path
    return outputs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path, nargs="?")
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--release-id")
    parser.add_argument("--source-id")
    parser.add_argument("--esp32-version")
    parser.add_argument("--mg24-image", type=Path)
    parser.add_argument("--mg24-version")
    parser.add_argument("--mg24-baud", type=int, default=115200)
    parser.add_argument("--variants", nargs="+", choices=tuple(VARIANTS), default=tuple(VARIANTS),
                        help="package variants to create; development candidates normally use full upgrade")
    parser.add_argument("--spiffsgen", type=Path, help="ESP-IDF components/spiffs/spiffsgen.py")
    parser.add_argument("--verify", type=Path, help="verify one existing package instead of creating packages")
    args = parser.parse_args()
    if args.verify:
        manifest, _payload = read_package(args.verify)
        print(f"Verified {args.verify}: {manifest['package_id']}")
        return
    required = (args.build_dir, args.output_dir, args.release_id, args.source_id, args.esp32_version,
                args.mg24_image, args.mg24_version)
    if not all(required):
        parser.error("build_dir and all package identity and MG24 image arguments are required")
    for variant, path in create_packages(args.build_dir, args.output_dir, args.release_id, args.source_id,
                                         args.esp32_version, args.mg24_image, args.mg24_version, args.mg24_baud,
                                         args.spiffsgen, args.variants).items():
        print(f"{variant}: {path}")


if __name__ == "__main__":
    main()
