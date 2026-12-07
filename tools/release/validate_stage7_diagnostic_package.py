#!/usr/bin/env python3
"""Validate local HTML, CSS and ES-module dependencies in a Stage 7 ZIP."""

import argparse
import posixpath
import re
import zipfile


IMPORT_RE = re.compile(r"(?:\bfrom\s*|\bimport\s*)[\"']([^\"']+)[\"']")
BLOCK_COMMENT_RE = re.compile(r"/\*.*?\*/", re.DOTALL)
HTML_ASSET_RE = re.compile(r"(?:src|href)\s*=\s*[\"']([^\"']+)[\"']", re.IGNORECASE)
CSS_URL_RE = re.compile(r"url\(\s*[\"']?([^\"')]+)[\"']?\s*\)", re.IGNORECASE)
DIAGNOSTIC = ".local/usb-diagnostic/stage7.html"


def local_target(source, specifier):
    if specifier.startswith(("https:", "http:", "data:", "blob:", "#")):
        return None
    path = posixpath.normpath(specifier.lstrip("/") if specifier.startswith("/")
                              else posixpath.join(posixpath.dirname(source), specifier))
    if path == ".." or path.startswith("../"):
        raise ValueError(f"dependency escapes package root: {source} -> {specifier}")
    return path


def validate(archive_path):
    with zipfile.ZipFile(archive_path) as archive:
        files = {name for name in archive.namelist() if not name.endswith("/")}
        if DIAGNOSTIC not in files:
            raise ValueError(f"missing {DIAGNOSTIC}")
        pending = [DIAGNOSTIC]
        checked = set()
        while pending:
            source = pending.pop()
            if source in checked:
                continue
            checked.add(source)
            text = archive.read(source).decode("utf-8")
            if source.endswith(".html"):
                specifiers = [m.group(1) for m in HTML_ASSET_RE.finditer(text)]
            elif source.endswith(".css"):
                specifiers = [m.group(1) for m in CSS_URL_RE.finditer(text)]
            elif source.endswith((".js", ".mjs")):
                module_text = BLOCK_COMMENT_RE.sub("", text)
                module_text = re.sub(r"(?m)^\s*//.*$", "", module_text)
                specifiers = [m.group(1) for m in IMPORT_RE.finditer(module_text)]
            else:
                continue
            for specifier in specifiers:
                target = local_target(source, specifier)
                if target is None:
                    continue
                if target not in files:
                    raise ValueError(f"missing packaged dependency: {source} -> {target}")
                if target.endswith((".html", ".css", ".js", ".mjs")):
                    pending.append(target)
        return len(checked)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive")
    args = parser.parse_args()
    try:
        count = validate(args.archive)
    except (OSError, zipfile.BadZipFile, UnicodeDecodeError, ValueError) as exc:
        parser.error(str(exc))
    print(f"Stage 7 package dependencies valid ({count} local documents checked)")


if __name__ == "__main__":
    main()
