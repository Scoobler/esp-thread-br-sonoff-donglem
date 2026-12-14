#!/usr/bin/env python3
"""Stage a transfer-ready, dependency-free browser regression-test ZIP.

The staged bundle contains the exact browser encryption source and Noble modules
embedded by the firmware, plus the Dongle-M flasher package/preflight modules
and their inherited v3 tests. It intentionally has no package-manager step.
"""
import argparse
import shutil
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
TESTS = ROOT / "tools" / "release" / "js_tests"
WEB = ROOT / "components" / "esp_br_settings" / "web"
FIXTURES = ROOT / "components" / "esp_br_settings" / "tests" / "fixtures"
FLASHER = ROOT / "site" / "flasher"


def copy_file(source: Path, destination: Path) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True,
                        help="new directory to stage, for example artifacts/v2.4.0-candidate/dongle-m-backup-js-tests")
    parser.add_argument("--zip", action="store_true", help="also create <output>.zip")
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        raise SystemExit(f"refusing to overwrite existing bundle: {output}")

    copy_file(TESTS / "package.json", output / "package.json")
    copy_file(TESTS / "README.md", output / "README.md")
    copy_file(TESTS / "backup_crypto.test.mjs", output / "backup_crypto.test.mjs")
    copy_file(FLASHER / "dmpkg.mjs", output / "flasher" / "dmpkg.mjs")
    copy_file(FLASHER / "flash-preflight.mjs", output / "flasher" / "flash-preflight.mjs")
    copy_file(FLASHER / "flash-progress.mjs", output / "flasher" / "flash-progress.mjs")
    copy_file(FLASHER / "tests" / "dmpkg.test.mjs", output / "flasher" / "tests" / "dmpkg.test.mjs")
    copy_file(FLASHER / "tests" / "flash-preflight.test.mjs",
              output / "flasher" / "tests" / "flash-preflight.test.mjs")
    copy_file(FLASHER / "tests" / "flash-progress.test.mjs",
              output / "flasher" / "tests" / "flash-progress.test.mjs")
    # Mirror the browser URL layout: /br/backup-crypto.js imports ../crypto/...
    # and therefore resolves to /crypto/... on the device.
    copy_file(WEB / "backup_crypto.js", output / "bundle" / "br" / "backup-crypto.js")
    copy_file(WEB / "settings.html", output / "bundle" / "settings.html")
    shutil.copytree(WEB / "crypto", output / "bundle" / "crypto")
    shutil.copytree(FIXTURES, output / "bundle" / "fixtures")

    if args.zip:
        archive = shutil.make_archive(str(output), "zip", output.parent, output.name)
        print(f"Created {archive}")
    print(f"Staged Node.js tests in {output}")


if __name__ == "__main__":
    main()
