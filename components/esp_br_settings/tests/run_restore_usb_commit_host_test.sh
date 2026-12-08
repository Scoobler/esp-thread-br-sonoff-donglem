#!/usr/bin/env bash
set -euo pipefail
: "${IDF_PATH:?source .local/activate-env.sh first}"
ROOT=$(git rev-parse --show-toplevel)
TEST_DIR=$(mktemp -d)
trap 'rm -rf "$TEST_DIR"' EXIT
python3 "$ROOT/components/esp_br_settings/tests/run_restore_service_host_test.py" --generate-usb-service "$TEST_DIR/restore_service.c"
"$ROOT/.local/toolchains/zig-aarch64-linux-0.14.1/zig" cc \
  -std=c11 -Wall -Wextra -Werror -Wno-error=unused-function -Wno-error=unused-variable -Wno-unused-function -Wno-unused-variable \
  -fsanitize=address,undefined \
  -I"$ROOT/examples/common/thread_border_router/tests/usb_management_stubs" \
  -I"$ROOT/examples/common/thread_border_router/include" \
  -I"$ROOT/components/dongle_m_usb_protocol/include" \
  -I"$ROOT/components/esp_br_settings/include" \
  -I"$IDF_PATH/components/json/cJSON" \
  "$ROOT/examples/common/thread_border_router/tests/dongle_m_usb_management_host_test.c" \
  "$ROOT/components/dongle_m_usb_protocol/src/dongle_usb_codec.c" \
  "$TEST_DIR/restore_service.c" \
  "$IDF_PATH/components/json/cJSON/cJSON.c" -lm \
  -o "$TEST_DIR/dongle-m-usb-restore-test"
"$TEST_DIR/dongle-m-usb-restore-test"
