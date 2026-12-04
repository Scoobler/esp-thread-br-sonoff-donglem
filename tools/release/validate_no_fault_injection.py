#!/usr/bin/env python3
"""Fail closed unless the generated production sdkconfig disables RCP injection."""

import argparse
import json
from pathlib import Path


def validate(path: Path) -> None:
    try:
        config = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"cannot read generated sdkconfig: {exc}") from exc
    if not isinstance(config, dict) or config.get("ESP_BR_DONGLE_M_RCP_FAULT_INJECTION") is not False:
        raise ValueError("generated ESP_BR_DONGLE_M_RCP_FAULT_INJECTION must be false")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdkconfig_json", type=Path)
    args = parser.parse_args()
    try:
        validate(args.sdkconfig_json)
    except ValueError as exc:
        print(f"error: {exc}")
        return 1
    print("Generated production sdkconfig disables RCP fault injection.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
