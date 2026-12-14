#!/usr/bin/env python3
"""Assemble and validate the public, self-hosted Dongle-M Web Flasher site."""

import argparse
import hashlib
import json
import shutil
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
FLASHER = ROOT / "site" / "flasher"
SHARED = ROOT / "site" / "shared"
BACKUP_WEB = ROOT / "components" / "esp_br_settings" / "web"
PRIVATE_MARKERS = (".local", "qualification", "fault-injection", "stage7-")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def copy_tree(source, destination, allowed_suffixes=None):
    for path in source.rglob("*"):
        if not path.is_file():
            continue
        if allowed_suffixes is not None and path.suffix not in allowed_suffixes:
            continue
        relative = path.relative_to(source)
        if any(part in {"tests", "__pycache__"} for part in relative.parts):
            continue
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)


def read_checksum(path):
    sidecar = path.with_name(path.name + ".sha256")
    if not sidecar.is_file():
        raise ValueError(f"missing checksum sidecar for {path.name}")
    value = sidecar.read_text(encoding="utf-8").split()[0]
    if value.lower() != digest(path):
        raise ValueError(f"checksum mismatch for {path.name}")
    return value.lower()


def validate_module_graph(output):
    """Reject missing or remote dependencies in the production browser graph."""
    import re

    output = Path(output)
    sources = [output / "flasher" / "flasher.js", output / "br" / "backup_crypto.js"]
    visited = set()
    while sources:
        source = sources.pop().resolve()
        if source in visited:
            continue
        visited.add(source)
        for dependency in re.findall(r"(?:from|import)\s*[\"']([^\"']+)[\"']", source.read_text(encoding="utf-8")):
            if dependency.startswith(("http:", "https:")):
                raise ValueError(f"remote runtime dependency remains in {source.name}: {dependency}")
            if dependency.startswith("."):
                target = (source.parent / dependency).resolve()
                if not target.is_file():
                    raise ValueError(f"local browser dependency is missing: {source.relative_to(output)} -> {dependency}")
                sources.append(target)


def assemble(output, release_dir, version):
    output = Path(output)
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    copy_tree(FLASHER, output / "flasher")
    index = (FLASHER / "index.html").read_text(encoding="utf-8")
    index = index.replace('src="./flasher.js"', 'src="./flasher/flasher.js"')
    (output / "index.html").write_text(index, encoding="utf-8")
    copy_tree(SHARED, output / "shared", {".mjs"})
    br = output / "br"
    br.mkdir()
    shutil.copy2(BACKUP_WEB / "backup_crypto.js", br / "backup_crypto.js")
    copy_tree(BACKUP_WEB / "crypto", output / "crypto", {".js"})
    for license_path in (BACKUP_WEB / "crypto").rglob("LICENSE"):
        target = output / "crypto" / license_path.relative_to(BACKUP_WEB / "crypto")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(license_path, target)

    release_dir = Path(release_dir)
    for path in release_dir.iterdir():
        if not path.is_file() or not (path.name.endswith(".bin") or path.name.endswith(".dmpkg") or path.name.endswith(".sha256")):
            continue
        target = output / path.name
        shutil.copy2(path, target)

    artifacts = {}
    names = {
        "full": f"sonoff-dongle-m-otbr-{version}-full.dmpkg",
        "upgrade": f"sonoff-dongle-m-otbr-{version}-upgrade.dmpkg",
        "full+rcp": f"sonoff-dongle-m-otbr-{version}-full-rcp.dmpkg",
        "upgrade+rcp": f"sonoff-dongle-m-otbr-{version}-upgrade-rcp.dmpkg",
    }
    package_paths = {key: output / name for key, name in names.items()}
    full = next(iter(sorted(output.glob(f"sonoff-dongle-m-otbr-{version}.bin"))), None)
    upgrade = next(iter(sorted(output.glob(f"sonoff-dongle-m-otbr-{version}-upgrade.bin"))), None)
    if all(path.is_file() for path in package_paths.values()):
        packages = {key: {"file": path.name, "sha256": read_checksum(path)} for key, path in package_paths.items()}
        manifest = {"version": version, "packages": packages}
        artifacts = {key: value["sha256"] for key, value in packages.items()}
    elif any(path.is_file() for path in package_paths.values()):
        raise ValueError("release contains an incomplete legacy DMPKG1 package set")
    elif full and upgrade:
        full_hash, upgrade_hash = read_checksum(full), read_checksum(upgrade)
        manifest = {
            "version": version,
            "full": {"file": full.name, "offset": 0, "sha256": full_hash},
            "upgrade": {"file": upgrade.name, "offset": 0x20000, "sha256": upgrade_hash},
        }
        full_bytes, upgrade_bytes = full.read_bytes(), upgrade.read_bytes()
        if len(full_bytes) <= 0x20000 or full_bytes[0x1000] != 0xE9:
            raise ValueError("Full image is missing its ESP32 bootloader at 0x1000")
        if not upgrade_bytes or upgrade_bytes[0] != 0xE9:
            raise ValueError("Upgrade image must begin with its ESP32 app at offset 0x20000")
        if len(upgrade_bytes) < 0x480000:
            raise ValueError("Upgrade image is shorter than the stable app/Web storage layout")
        if full_bytes[0x20000:0x20000 + 0x300000] != upgrade_bytes[:0x300000]:
            raise ValueError("Full and Upgrade images do not contain the same first application slot")
        artifacts = {"full": full_hash, "upgrade": upgrade_hash}
    else:
        # Preserve older published DMPKG1 releases and their discovery format.
        raise ValueError("release does not contain a complete Full/Upgrade image set or legacy DMPKG1 set")
    (output / "firmware.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    for path in output.rglob("*"):
        if path.is_file() and any(marker in str(path.relative_to(output)).lower() for marker in PRIVATE_MARKERS):
            raise ValueError(f"private diagnostic or qualification artifact entered deployment: {path.relative_to(output)}")
    required = [output / "flasher" / "flasher.js", output / "flasher" / "vendor" / "esptool-js" / "bundle.js",
                output / "flasher" / "rcp-readiness.mjs",
                output / "shared" / "dongle-usb-connection.mjs", br / "backup_crypto.js",
                output / "crypto" / "noble-ciphers" / "aes.js", output / "firmware.json"]
    for path in required:
        if not path.is_file():
            raise ValueError(f"deployment dependency is missing: {path.relative_to(output)}")
    validate_module_graph(output)
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--release-dir", type=Path, required=True)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    manifest = assemble(args.output, args.release_dir, args.version)
    print(f"Assembled self-hosted Web Flasher: {args.output}")
    print(f"Firmware manifest: {json.dumps(manifest, sort_keys=True)}")


if __name__ == "__main__":
    main()
