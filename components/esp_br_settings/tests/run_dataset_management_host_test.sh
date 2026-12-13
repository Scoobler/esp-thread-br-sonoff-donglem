#!/usr/bin/env bash
set -euo pipefail

ROOT=$(git rev-parse --show-toplevel)
TEST_DIR=$(mktemp -d)
trap 'rm -rf "$TEST_DIR"' EXIT
CC=${CC:-cc}
CJSON_DIR=${CJSON_PATH:?set CJSON_PATH to the directory containing cJSON.c}

"$CC" \
  -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$ROOT/components/esp_br_settings/tests/dataset_stubs" \
  -I"$ROOT/components/esp_br_settings/include" \
  -I"$ROOT/components/esp_br_settings/src" \
  -I"$CJSON_DIR" \
  "$ROOT/components/esp_br_settings/tests/test_dataset_management_host.c" \
  "$ROOT/components/esp_br_settings/src/esp_br_settings_dataset.c" \
  "$CJSON_DIR/cJSON.c" \
  -o "$TEST_DIR/dataset-management-test"

"$TEST_DIR/dataset-management-test"
