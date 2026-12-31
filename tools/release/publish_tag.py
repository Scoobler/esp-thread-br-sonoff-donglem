"""Publish from exactly one tag-selected input. Run only in the protected tag release job."""

import argparse
import json
import os
import re
import subprocess
import tempfile
import time
from pathlib import Path

from qualified_release import (RECORDS, ROOT, digest,
                               require, tag_route, publication_gate, verify, version_arg)


def gh(*args):
    return subprocess.check_output(["gh", *args], text=True, stderr=subprocess.PIPE, timeout=180).strip()


BACKOFF = (1, 2, 4, 8)
GH_ERRORS = (subprocess.CalledProcessError, subprocess.TimeoutExpired)


def transient(error):
    return isinstance(error, subprocess.TimeoutExpired) or re.search(
        r"HTTP (?:429|5[0-9]{2})\b", error.stderr or "")


def read_api(*args):
    for delay in (*BACKOFF, None):
        try:
            return json.loads(gh("api", *args))
        except GH_ERRORS as error:
            if delay is None or not transient(error):
                raise
            print(f"Transient GitHub read failure, retrying in {delay}s")
            time.sleep(delay)


def create_draft(version, notes_path):
    # An HTTP error can arrive after GitHub has committed the POST.
    for attempt in range(3):
        try:
            gh("release", "create", version, "--draft", "--verify-tag", "--title", version,
               "--notes-file", str(notes_path))
        except GH_ERRORS as error:
            if not transient(error):
                raise
            retry = attempt < 2
        else:
            retry = False

        for delay in (0, *BACKOFF):
            if delay:
                time.sleep(delay)
            rid = release_id(version)
            if rid is not None:
                return rid
        if not retry:
            raise ValueError("release draft missing after reconciliation")
        print("Transient create failure and no visible draft, retrying creation")


def release_id(version):
    # Include private drafts; failure to list must never look like an empty result.
    pages = read_api("--paginate", "--slurp", "repos/{owner}/{repo}/releases?per_page=100")
    require(isinstance(pages, list) and pages and all(isinstance(page, list) for page in pages),
            "invalid release listing")
    matches = [r["id"] for page in pages for r in page if r["tag_name"] == version]
    require(len(matches) <= 1, "ambiguous GitHub release or draft")
    require(all(type(rid) is int and rid > 0 for rid in matches), "invalid release ID")
    return matches[0] if matches else None


def validate_remote(remote, version, notes, expected, allow_missing=False):
    require(remote["tag_name"] == remote["name"] == version and remote["prerelease"] is False,
            "wrong release tag, title or prerelease state")
    require(remote["body"].strip().replace("\r\n", "\n") == notes.strip(), "release notes differ from tag")
    found = set()
    for asset in remote["assets"]:
        name = asset["name"]
        require(name in expected and name not in found and not asset.get("label"),
                "unexpected or duplicate release asset")
        require(asset["state"] == "uploaded" and asset["digest"] == "sha256:" + expected[name],
                f"remote asset digest or upload state mismatch: {name}")
        found.add(name)
    missing = set(expected) - found
    require(not missing or (remote["draft"] and allow_missing), "incomplete release assets")
    return sorted(missing)


def publish(version, route, temp):
    require(route == tag_route(version), "release route disagrees with tagged source")
    head = publication_gate(version, os.environ)
    notes_path = ROOT / "docs/releases" / (version + ".md")
    notes = notes_path.read_text()
    require(notes.strip(), "empty release notes")
    rid = release_id(version)
    if route == "prebuilt":
        require(rid is not None, "stage the qualified assets in the release draft first")
        record = json.loads((RECORDS / (version + ".json")).read_text())
        # Check names and remote hashes before downloading anything from the draft.
        validate_remote(read_api(f"repos/{{owner}}/{{repo}}/releases/{rid}"),
                        version, notes, record["assets"])
        assets = temp / "assets"
        gh("release", "download", version, "--dir", str(assets))
    else:
        assets = Path("promotion/assets")
        evidence = assets.parent / "candidate.json"
        record = json.loads(evidence.read_text())
        require(record["firmware_source"] == record["candidate_source"] == head, "wrong build revision")
    verify(version, assets, temp / "pages", record)
    expected = dict(record["assets"])
    if route == "build":
        expected["candidate.json"] = digest(evidence)
        if rid is None:
            rid = create_draft(version, notes_path)
    require(rid is not None, "release draft missing")
    endpoint = f"repos/{{owner}}/{{repo}}/releases/{rid}"
    remote = read_api(endpoint)
    missing = validate_remote(remote, version, notes, expected, allow_missing=(route == "build"))
    if missing:
        require(release_id(version) == rid, "release changed before upload")
        paths = [evidence if name == "candidate.json" else assets / name for name in missing]
        gh("release", "upload", version, *map(str, paths))
    remote = read_api(endpoint)
    validate_remote(remote, version, notes, expected)
    if remote["draft"]:
        require(release_id(version) == rid, "release changed before publication")
        gh("api", "--method", "PATCH", endpoint, "-F", "draft=false")
    published = read_api(endpoint)
    require(published["draft"] is False, "release still in draft")
    validate_remote(published, version, notes, expected)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", type=version_arg)
    parser.add_argument("route", choices=("prebuilt", "build"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as scratch:
        publish(args.version, args.route, Path(scratch))
