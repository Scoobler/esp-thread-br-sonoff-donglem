#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT=$(mktemp)
trap 'rm -f "$OUT"' EXIT
"$ROOT/.local/toolchains/zig-aarch64-linux-0.14.1/zig" cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$ROOT/components/esp_ot_br_server/include" \
  "$ROOT/components/esp_ot_br_server/src/esp_br_http_security.c" \
  "$ROOT/components/esp_br_settings/tests/test_http_mutation_guard.c" -o "$OUT"
"$OUT"
