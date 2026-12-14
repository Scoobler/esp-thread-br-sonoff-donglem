#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../../.." && pwd)
TEST_DIR=$(mktemp -d)
trap 'rm -rf "$TEST_DIR"' EXIT
CC=${CC:-cc}
"$CC" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$ROOT/examples/common/thread_border_router/tests/usb_management_stubs" \
    -I"$ROOT/examples/common/thread_border_router/include" \
    -I"$ROOT/examples/basic_thread_border_router/main" \
    "$ROOT/examples/common/thread_border_router/tests/dongle_m_rcp_startup_test.c" \
    "$ROOT/examples/basic_thread_border_router/main/dongle_m_rcp_startup.c" \
    "$ROOT/examples/common/thread_border_router/src/dongle_m_rcp_manager.c" \
    -o "$TEST_DIR/rcp-startup-test"
"$TEST_DIR/rcp-startup-test"
