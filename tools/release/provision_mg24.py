"""Supply the approved embedded GBL using four protected Actions environment secrets."""

import argparse
import base64
import os
import subprocess
import tempfile
from pathlib import Path

from qualified_release import GBL_HASH
from verify_dongle_m_rcp_firmware import verify_firmware

INPUT = Path(".local/firmware/donglem_mg24_openthread_stable_2.4.4_115200.gbl")
CHUNK = 30066
KEYS = [f"MG24_GBL_PART_{i}" for i in range(1, 5)]


def configure(path, repo):
    verify_firmware(path, 120264, GBL_HASH)
    data = path.read_bytes()
    for index, key in enumerate(KEYS):
        chunk = data[index * CHUNK:(index + 1) * CHUNK]
        subprocess.run(["gh", "secret", "set", key, "--repo", repo, "--env", "firmware-candidate"],
                       input=base64.b64encode(chunk), check=True)


def restore(target):
    data = b"".join(base64.b64decode(os.environ[key], validate=True) for key in KEYS)
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=target.parent) as staging:
        staging.write(data)
        staging.flush()
        print(verify_firmware(Path(staging.name), 120264, GBL_HASH))
        os.link(staging.name, target)  # Refuse an existing input, install verified bytes atomically.


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    setup = sub.add_parser("configure")
    setup.add_argument("file", type=Path)
    setup.add_argument("--repo", required=True)
    sub.add_parser("restore")
    args = parser.parse_args()
    if args.command == "configure":
        configure(args.file, args.repo)
    else:
        restore(INPUT)
