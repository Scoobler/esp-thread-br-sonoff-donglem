#!/usr/bin/env python3
"""Validate the effective SDK configuration required by released Dongle-M features."""

import argparse
from pathlib import Path


COMMON_REQUIRED_VALUES = {
    "CONFIG_OPENTHREAD_ENABLED": "y",
    "CONFIG_OPENTHREAD_BORDER_ROUTER": "y",
    "CONFIG_OPENTHREAD_RADIO_SPINEL_UART": "y",
    "CONFIG_OPENTHREAD_SPINEL_ONLY": "y",
    "CONFIG_OPENTHREAD_RADIO_TREL": "y",
    "CONFIG_OPENTHREAD_CONSOLE_ENABLE": "y",
    "CONFIG_OPENTHREAD_CLI": "y",
    "CONFIG_OPENTHREAD_RCP_COMMAND": "y",
    "CONFIG_OPENTHREAD_CLI_OTA": "y",
    "CONFIG_ESP_BR_SETTINGS": "y",
    "CONFIG_ESP_BR_SETTINGS_TREL_DEFAULT": "y",
    "CONFIG_ESP_BR_RCP_UART_PORT": "1",
    "CONFIG_EXAMPLE_CONNECT_WIFI": "y",
    "CONFIG_OPENTHREAD_BR_AUTO_START": "y",
    "CONFIG_ESP_BR_DONGLE_M_WEB_GATE": "y",
    "CONFIG_OPENTHREAD_BR_SOFTAP_SETUP": "y",
    "CONFIG_OPENTHREAD_CLI_WIFI": "y",
}

COMMON_REQUIRED_DISABLED = {
    "CONFIG_OPENTHREAD_RX_ON_WHEN_IDLE",
    "CONFIG_OPENTHREAD_BR_START_WEB",
    "CONFIG_AUTO_UPDATE_RCP",
}

# These are effective, not merely default, settings.  They protect the board
# profile and the released v2.3.x/v2.4.x feature set from stale sdkconfig files.
REQUIRED_VALUES = {
    **COMMON_REQUIRED_VALUES,
    "CONFIG_IDF_TARGET": '"esp32"',
    "CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M": "y",
    "CONFIG_ESP_CONSOLE_UART": "y",
    "CONFIG_ESP_CONSOLE_UART_NUM": "0",
    "CONFIG_ESP_BR_RCP_UART_BAUDRATE": "115200",
    "CONFIG_PIN_TO_RCP_TX": "13",
    "CONFIG_PIN_TO_RCP_RX": "17",
    "CONFIG_PIN_TO_RCP_RESET": "15",
    "CONFIG_PIN_TO_RCP_BOOT": "12",
    "CONFIG_EXAMPLE_CONNECT_ETHERNET": "y",
    "CONFIG_EXAMPLE_USE_INTERNAL_ETHERNET": "y",
    "CONFIG_EXAMPLE_ETH_PHY_IP101": "y",
    "CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY": "y",
}

REQUIRED_DISABLED = COMMON_REQUIRED_DISABLED | {
    "CONFIG_ESP_BR_DONGLE_M_RCP_RECOVERY_RESET",
    "CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION",
}

MP10_REQUIRED_VALUES = {
    **COMMON_REQUIRED_VALUES,
    "CONFIG_IDF_TARGET": '"esp32s3"',
    "CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_MP10": "y",
    "CONFIG_ESP_BR_BOARD_SONOFF_DONGLE": "y",
    "CONFIG_ESP_BR_BOARD_HAS_ETHERNET": "y",
    "CONFIG_ESP_BR_BOARD_ETH_CH390": "y",
    "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG": "y",
    "CONFIG_ESP_BR_RCP_UART_BAUDRATE": "460800",
    "CONFIG_PIN_TO_RCP_TX": "18",
    "CONFIG_PIN_TO_RCP_RX": "17",
    "CONFIG_PIN_TO_RCP_RESET": "21",
    "CONFIG_PIN_TO_RCP_BOOT": "16",
}

MP10_REQUIRED_DISABLED = COMMON_REQUIRED_DISABLED | {
    "CONFIG_SPIRAM",
    "CONFIG_EXAMPLE_CONNECT_ETHERNET",
}


def parse_sdkconfig(path: Path) -> dict[str, str]:
    """Return Kconfig values, representing disabled symbols as ``n``."""
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
        elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
            values[line[2:-11]] = "n"
    return values


def validate_sdkconfig(path: Path, fault_injection: bool = False, board: str = "dongle-m") -> list[str]:
    if not path.is_file():
        return [f"missing effective SDK configuration: {path}"]
    values = parse_sdkconfig(path)
    required_values = MP10_REQUIRED_VALUES if board == "dongle-mp10" else REQUIRED_VALUES
    required_disabled = MP10_REQUIRED_DISABLED if board == "dongle-mp10" else REQUIRED_DISABLED
    failures = []
    for key, expected in required_values.items():
        actual = values.get(key, "<missing>")
        if actual != expected:
            failures.append(f"{key}: expected {expected}, got {actual}")
    for key in required_disabled:
        actual = values.get(key, "<missing>")
        if key == "CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION" and fault_injection:
            if actual != "y":
                failures.append(f"{key}: expected y for private fault-injection build, got {actual}")
        elif actual != "n":
            failures.append(f"{key}: expected disabled, got {actual}")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdkconfig", type=Path, help="effective generated SDK configuration")
    parser.add_argument("--board", choices=("dongle-m", "dongle-mp10"), default="dongle-m",
                        help="target Sonoff Dongle board profile")
    parser.add_argument("--fault-injection", action="store_true",
                        help="validate the private test-only fault-injection symbol")
    args = parser.parse_args()
    failures = validate_sdkconfig(args.sdkconfig, args.fault_injection, board=args.board)
    if failures:
        for failure in failures:
            print(f"error: {failure}")
        return 1
    print(f"Validated {args.board} effective SDK configuration: {args.sdkconfig}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
