"""Prepare candidate assets and verify frozen releases without building firmware."""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from assemble_web_flasher import ROOT, assemble, digest
from create_upgrade_image import APP0, APP1, WEB, EXPECTED, check_partition_table
from verify_dongle_m_rcp_firmware import GBL_HEADER

CI_DOCS = ROOT / "docs/ci"
PROVENANCE = CI_DOCS / "sonoff-mg24-2.4.4.json"
NOTICE = "SONOFF-RCP-NOTICE.txt"
RECORDS = Path(__file__).resolve().parent / "qualified"
GBL_HASH = "d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f"
SOURCE_REFERENCE = f"docs/ci/{PROVENANCE.name}#sha256={GBL_HASH}"

# Release preparation may adjust host-only test infrastructure after the
# qualified firmware checkpoint. Keep this list path-specific: production
# components, browser code, SDK defaults and partition inputs remain guarded.
RELEASE_PREPARATION_FILES = {
    "components/esp_br_settings/tests/run_dataset_management_host_test.sh",
    "components/esp_br_settings/tests/run_http_mutation_guard_host_test.sh",
    "components/esp_br_settings/tests/run_restore_service_host_test.py",
    "components/esp_br_settings/tests/run_restore_usb_commit_host_test.sh",
    "components/esp_ot_br_server/tests/run_host_tests.py",
    "examples/common/thread_border_router/tests/dongle_m_usb_management_host_test.c",
    "examples/common/thread_border_router/tests/test_dongle_m_startup_contract.py",
    "pytest.ini",
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def version_arg(value):
    require(re.fullmatch(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", value),
            "expected a stable vMAJOR.MINOR.PATCH")
    return value


def distribution_gate(env):
    provenance = json.loads(PROVENANCE.read_text())
    require(provenance["sha256"] == GBL_HASH and provenance["size"] == 120264
            and provenance["permission"].strip() and provenance["acquisition"].strip(),
            "incomplete SONOFF provenance")
    expected = {
        "MG24_REDISTRIBUTION_APPROVED": "true",
        "MG24_FIRMWARE_VERSION": provenance["version"],
        "MG24_FIRMWARE_SHA256": GBL_HASH,
        "MG24_SOURCE_REFERENCE": SOURCE_REFERENCE,
        "MG24_ATTRIBUTION": (CI_DOCS / NOTICE).read_text().strip(),
    }
    for key, value in expected.items():
        require(value and env.get(key, "").strip() == value, f"distribution gate failed for {key}")


def release_names(version):
    stem = f"sonoff-dongle-m-otbr-{version}"
    images = [stem + ".bin", stem + "-upgrade.bin"]
    return images + [name + ".sha256" for name in images] + [NOTICE]


def inventory(directory):
    require(directory.is_dir() and not directory.is_symlink(), "expected a plain directory")
    files = {}
    for path in sorted(directory.rglob("*")):
        require(not path.is_symlink() and (path.is_dir() or path.is_file()), "unexpected special file")
        if path.is_file():
            files[path.relative_to(directory).as_posix()] = digest(path)
    return files


def check_images(directory, version, scratch):
    full_name, upgrade_name, *_ = release_names(version)
    full = (directory / full_name).read_bytes()
    upgrade = (directory / upgrade_name).read_bytes()
    end = WEB + EXPECTED["web_storage"][1]
    require(len(full) == end and len(upgrade) == end - APP0, "incorrect stable image sizes")
    require(full[:0x1000] == b"\xff" * 0x1000 and full[0x9000:APP0] == b"\xff" * (APP0 - 0x9000),
            "unexpected data in reserved or persistent settings area")
    table = scratch / "partition-table.bin"
    table.write_bytes(full[0x8000:0x9000])
    check_partition_table(table)
    require(full[0x1000] == 0xE9 and upgrade[0] == 0xE9, "invalid ESP image header")
    require(upgrade[32:36] == bytes.fromhex("3254cdab") and
            upgrade[48:80].split(b"\0", 1)[0] == version.encode(), "embedded app version mismatch")
    require(upgrade[144:176].split(b"\0", 1)[0] == b"v5.5.6", "ESP-IDF version mismatch")
    slot = upgrade[:APP1 - APP0]
    require(full[APP0:APP1] == slot == upgrade[APP1 - APP0:WEB - APP0]
            and full[WEB:] == upgrade[WEB - APP0:], "inconsistent OTA slots or web storage")
    require(full[APP1:WEB] == b"\xff" * len(slot), "unexpected Full image OTA1 data")
    position = slot.find(GBL_HEADER)
    while position >= 0:
        if hashlib.sha256(slot[position:position + 120264]).hexdigest() == GBL_HASH:
            break
        position = slot.find(GBL_HEADER, position + 1)
    require(position >= 0, "approved embedded GBL absent from application")
    provenance = json.loads(PROVENANCE.read_text())
    require(provenance["spinel"].encode() in slot, "embedded RCP identity missing")
    images = {}
    for key, name, offset in (("full", full_name, 0), ("upgrade", upgrade_name, APP0)):
        image = directory / name
        checksum = digest(image)
        require((directory / (name + ".sha256")).read_bytes() == f"{checksum}  {name}\n".encode(),
                "incorrect checksum sidecar")
        images[key] = dict(file=name, size=image.stat().st_size, sha256=checksum, offset=offset)
    return images


def archive_name(version):
    return f"sonoff-dongle-m-web-flasher-{version}.zip"


def site_archive(site, target):
    # Fixed metadata and stored bytes make the hash independent of zlib, mtimes and umask.
    with ZipFile(target, "x") as archive:
        for name in sorted(inventory(site)):
            entry = ZipInfo(name)
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            archive.writestr(entry, (site / name).read_bytes())


def reference_site(directory, version, scratch):
    require((directory / NOTICE).read_bytes() == (CI_DOCS / NOTICE).read_bytes(), "SONOFF notice mismatch")
    images = check_images(directory, version, scratch)
    site = scratch / "site"
    manifest = assemble(site, directory, version)
    expected = {"version": version}
    for key, image in images.items():
        expected[key] = {k: image[k] for k in ("file", "sha256", "offset")}
    require(manifest == expected, "incorrect release manifest")
    shutil.copyfile(directory / NOTICE, site / NOTICE)
    public_assets = set(release_names(version) + ["firmware.json"])
    for name in inventory(site):
        path = Path(name)
        require(not any(part.startswith(".") for part in path.parts) and
                (name in public_assets or path.suffix in {".html", ".js", ".mjs", ".css"}
                 or path.name in {"LICENSE", "NOTICE.md"}), f"unexpected site asset: {name}")
    return images, site


def pack(version, directory, output, source, qualified):
    for revision in (source, qualified):
        require(re.fullmatch("[0-9a-f]{40}", revision), "expected full Git commit")
    names = release_names(version)
    require({p.name for p in directory.iterdir()} == set(names + ["site"]), "unexpected candidate contents")
    require(not output.resolve().is_relative_to(directory.resolve()), "output overlaps candidate")
    inventory(directory)
    with tempfile.TemporaryDirectory() as temp:
        images, reference = reference_site(directory, version, Path(temp))
        require(inventory(directory / "site") == inventory(reference), "candidate site differs from source or assets")
        output.mkdir(parents=True, exist_ok=False)
        assets = output / "assets"
        assets.mkdir()
        for name in names:
            shutil.copyfile(directory / name, assets / name)
        site_archive(directory / "site", assets / archive_name(version))
    record = dict(version=version, firmware_source=source, candidate_source=qualified,
                  esp_idf="v5.5.6", provenance_sha256=digest(PROVENANCE), images=images,
                  assets=inventory(assets))
    (output / "candidate.json").write_text(json.dumps(record, indent=2) + "\n")
    return record


def verify(version, assets, pages, record):
    require(set(record) == {"version", "firmware_source", "candidate_source", "esp_idf",
                            "provenance_sha256", "images", "assets"}, "unexpected release metadata")
    require(record["esp_idf"] == "v5.5.6" and record["version"] == version and record["provenance_sha256"] == digest(PROVENANCE),
            "release version or provenance mismatch")
    require(set(record["assets"]) == set(release_names(version) + [archive_name(version)]),
            "unapproved release asset names")
    require(inventory(assets) == record["assets"], "release asset set or digest mismatch")
    require(not pages.resolve().is_relative_to(assets.resolve()), "output overlaps release assets")
    with tempfile.TemporaryDirectory() as temp:
        images, reference = reference_site(assets, version, Path(temp))
        require(images == record["images"], "release image record mismatch")
        # Only copy expected members of the hash-pinned archive, using trusted destination paths.
        expected = inventory(reference)
        with ZipFile(assets / archive_name(version)) as archive:
            require(sorted(archive.namelist()) == sorted(expected), "Web Flasher file list mismatch")
            require(not pages.exists(), "Pages output already exists")
            staged = Path(temp) / "verified"
            for name, checksum in expected.items():
                data = archive.read(name)
                require(hashlib.sha256(data).hexdigest() == checksum, f"Web Flasher mismatch: {name}")
                target = staged / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            shutil.copytree(staged, pages)


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def check_source(record, head):
    firmware, candidate = record["firmware_source"], record["candidate_source"]
    for revision in (firmware, candidate, head):
        require(re.fullmatch("[0-9a-f]{40}", revision), "expected full source revision")
    for older, newer in ((firmware, candidate), (candidate, head)):
        git("merge-base", "--is-ancestor", older, newer)
    # Fail closed on new paths outside documentation, CI and release preparation.
    allowed = ("docs/", ".github/workflows/", "tools/release/qualified/", "tools/release/tests/")
    files = {"AGENTS.md", "CHANGELOG.md", "README.md", ".gitignore",
             "tools/release/qualified_release.py", "tools/release/provision_mg24.py",
             "tools/release/publish_tag.py", "tools/release/validate_no_fault_injection.py",
             "tools/release/restore_annotated_tag.py"}
    files.update(RELEASE_PREPARATION_FILES)
    changed = git("diff", "--name-only", "--no-renames", firmware, head).splitlines()
    for path in changed:
        require(path in files or path.startswith(allowed), f"source differs from qualified firmware: {path}")


def tag_route(version):
    path = RECORDS / (version + ".json")
    if path.is_file():
        return "prebuilt"
    require(version != "v3.0.0", "missing mandatory v3.0.0 qualification record")
    return "build"


def tagged_source(version):
    require(git("cat-file", "-t", "refs/tags/" + version) == "tag", "expected annotated version tag")
    head = git("rev-parse", "HEAD")
    require(git("rev-parse", f"refs/tags/{version}^{{commit}}") == head, "tag and checkout differ")
    git("merge-base", "--is-ancestor", head, "refs/remotes/origin/main")
    return head


def published_record(version, directory, scratch):
    """Extract the evidence file of a tag-built release outside the public asset set."""
    if tag_route(version) == "prebuilt":
        return directory, json.loads((RECORDS / (version + ".json")).read_text())
    record = json.loads((directory / "candidate.json").read_text())
    head = tagged_source(version)
    require(record["firmware_source"] == record["candidate_source"] == head, "CI build source differs from tag")
    assets = scratch / "assets"
    assets.mkdir()
    require(set(inventory(directory)) == set(release_names(version) + [archive_name(version), "candidate.json"]),
            "unexpected published files")
    for name in release_names(version) + [archive_name(version)]:
        shutil.copyfile(directory / name, assets / name)
    return assets, record


def publication_gate(version, env):
    distribution_gate(env)
    head = tagged_source(version)
    notes = ROOT / "docs/releases" / (version + ".md")
    require(notes.read_text().strip(), "missing release notes")
    if tag_route(version) == "prebuilt":
        path = RECORDS / (version + ".json")
        check_source(json.loads(path.read_text()), head)
        require(env.get("QUALIFIED_PUBLICATION_APPROVAL") == f"{version}@{digest(path)}",
                "owner approval for the qualified release record is missing")
    return head


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="action", required=True)
    subs.add_parser("distribution-gate")
    prepare = subs.add_parser("pack")
    prepare.add_argument("version", type=version_arg)
    prepare.add_argument("directory", type=Path)
    prepare.add_argument("output", type=Path)
    prepare.add_argument("--source", required=True)
    prepare.add_argument("--candidate-source")
    for action in ("verify", "verify-published", "publication-gate", "tag-route"):
        sub = subs.add_parser(action)
        sub.add_argument("version", type=version_arg)
        if action in ("verify", "verify-published"):
            sub.add_argument("assets", type=Path)
            sub.add_argument("pages", type=Path)
    args = parser.parse_args()
    if args.action == "distribution-gate":
        distribution_gate(os.environ)
    elif args.action == "pack":
        pack(args.version, args.directory, args.output, args.source, args.candidate_source or args.source)
    elif args.action == "tag-route":
        tagged_source(args.version)
        print(f"route={tag_route(args.version)}")
        return
    elif args.action == "publication-gate":
        publication_gate(args.version, os.environ)
    else:
        with tempfile.TemporaryDirectory() as temp:
            if args.action == "verify-published":
                assets, record = published_record(args.version, args.assets, Path(temp))
            else:
                assets = args.assets
                record = json.loads((RECORDS / (args.version + ".json")).read_text())
            check_source(record, git("rev-parse", "HEAD"))
            verify(args.version, assets, args.pages, record)
    print(f"{args.action} passed")


if __name__ == "__main__":
    main()
