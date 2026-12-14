#!/usr/bin/env python3
"""Create a Dongle-M build from defaults without reusing a source-tree sdkconfig."""

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT / "examples" / "basic_thread_border_router"
BOARD_CONFIGS = {
    "dongle-m": {
        "defaults": PROJECT / "sdkconfig.defaults.sonoff_dongle_m",
        "target": "esp32",
        "sdkconfig_name": "sdkconfig.dongle_m",
    },
    "dongle-mp10": {
        "defaults": PROJECT / "sdkconfig.defaults.sonoff_dongle_mp10",
        "target": "esp32s3",
        "sdkconfig_name": "sdkconfig.dongle_mp10",
    },
}
FAULT_DEFAULTS = PROJECT / "sdkconfig.defaults.sonoff_dongle_m.fault_injection"
VALIDATOR = ROOT / "tools" / "release" / "validate_dongle_m_sdkconfig.py"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", choices=tuple(BOARD_CONFIGS), default="dongle-m",
                        help="target Sonoff Dongle board profile")
    parser.add_argument("--build-dir", required=True, type=Path,
                        help="new candidate build directory (must not contain an effective sdkconfig)")
    parser.add_argument("--project-ver", help="optional official PROJECT_VER override")
    parser.add_argument("--fault-injection", action="store_true",
                        help="private validation build; enables test-only RCP fault injection")
    args = parser.parse_args()

    if args.fault_injection and args.board != "dongle-m":
        parser.error("--fault-injection is only supported for --board dongle-m")

    board_cfg = BOARD_CONFIGS[args.board]
    build_dir = args.build_dir.resolve()
    effective_sdkconfig = build_dir / board_cfg["sdkconfig_name"]
    if effective_sdkconfig.exists():
        parser.error(
            f"refusing to reuse {effective_sdkconfig}; choose a new candidate directory "
            "so defaults are regenerated"
        )
    build_dir.mkdir(parents=True, exist_ok=True)

    idf_py = shutil.which("idf.py")
    if idf_py:
        command = [idf_py]
    else:
        idf_path = os.environ.get("IDF_PATH")
        if not idf_path:
            parser.error("idf.py is not on PATH and IDF_PATH is not set")
        command = [sys.executable, str(Path(idf_path) / "tools" / "idf.py")]

    defaults = f"{board_cfg['defaults']};{FAULT_DEFAULTS}" if args.fault_injection else str(board_cfg["defaults"])
    command.extend([
        "-B", str(build_dir),
        "-D", f"SDKCONFIG={effective_sdkconfig}",
        "-D", f"SDKCONFIG_DEFAULTS={defaults}",
        "-D", f"IDF_TARGET={board_cfg['target']}",
    ])
    if args.project_ver:
        command.extend(["-D", f"PROJECT_VER={args.project_ver}"])
    command.append("build")
    subprocess.run(command, cwd=PROJECT, check=True, env=os.environ.copy())
    validator_command = [sys.executable, str(VALIDATOR), "--board", args.board, str(effective_sdkconfig)]
    if args.fault_injection:
        validator_command.append("--fault-injection")
    subprocess.run(validator_command, check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
