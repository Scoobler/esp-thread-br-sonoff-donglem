#!/usr/bin/env bash
set -euo pipefail

: "${IDF_PATH:?source .local/activate-env.sh first}"
ROOT=$(git rev-parse --show-toplevel)
TEST_DIR=$(mktemp -d)
trap 'rm -rf "$TEST_DIR"' EXIT

"$ROOT/.local/toolchains/zig-aarch64-linux-0.14.1/zig" cc \
  -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$ROOT/components/esp_br_settings/tests/dataset_stubs" \
  -I"$ROOT/components/esp_br_settings/include" \
  -I"$ROOT/components/esp_br_settings/src" \
  -I"$IDF_PATH/components/json/cJSON" \
  "$ROOT/components/esp_br_settings/tests/test_dataset_management_host.c" \
  "$ROOT/components/esp_br_settings/src/esp_br_settings_dataset.c" \
  "$IDF_PATH/components/json/cJSON/cJSON.c" \
  -o "$TEST_DIR/dataset-management-test"

"$TEST_DIR/dataset-management-test"
