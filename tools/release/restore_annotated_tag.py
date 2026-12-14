#!/usr/bin/env python3
"""Restore and verify the annotated tag checkout may replace with its commit."""

import argparse
import re
import subprocess
from pathlib import Path


def git(root, *args):
    return subprocess.check_output(["git", *args], cwd=root, text=True).strip()


def restore(version, event_ref, event_sha, root=Path.cwd()):
    if not re.fullmatch(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", version):
        raise ValueError("expected a stable vMAJOR.MINOR.PATCH tag")
    if event_ref != f"refs/tags/{version}":
        raise ValueError("GitHub event ref does not match the requested version tag")
    if not re.fullmatch(r"[0-9a-f]{40}", event_sha):
        raise ValueError("expected a full GitHub event commit SHA")

    head = git(root, "rev-parse", "HEAD")
    if head != event_sha:
        raise ValueError("checked-out commit does not match the GitHub event SHA")

    tag_ref = f"refs/tags/{version}"
    # actions/checkout can fetch the peeled commit directly into tag_ref,
    # replacing the annotated object. Fetch the remote tag ref explicitly.
    subprocess.run(
        ["git", "fetch", "--no-tags", "--force", "origin", f"+{tag_ref}:{tag_ref}"],
        cwd=root,
        check=True,
    )
    remote = git(root, "ls-remote", "--refs", "origin", tag_ref).split()
    if len(remote) != 2 or remote[1] != tag_ref:
        raise ValueError("remote version tag is missing or ambiguous")
    tag_object = git(root, "rev-parse", tag_ref)
    if tag_object != remote[0] or git(root, "cat-file", "-t", tag_ref) != "tag":
        raise ValueError("remote version tag is not an annotated tag object")
    peeled = git(root, "rev-parse", f"{tag_ref}^{{commit}}")
    if peeled != event_sha:
        raise ValueError("annotated tag target does not match the GitHub event SHA")
    return tag_object, peeled


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version")
    parser.add_argument("event_ref")
    parser.add_argument("event_sha")
    args = parser.parse_args()
    try:
        tag_object, commit = restore(args.version, args.event_ref, args.event_sha)
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    print(f"annotated_tag={args.version}")
    print(f"tag_object={tag_object}")
    print(f"event_commit={commit}")


if __name__ == "__main__":
    main()
