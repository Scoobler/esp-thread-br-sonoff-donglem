## Dongle-M console ownership and activation

The Dongle-M uses its own UART0 line reader and ESP-IDF command registry;
other boards retain the upstream REPL. The reader supports ordinary typing,
Backspace/Delete, Enter, Ctrl-C cancellation and Ctrl-U clearing. Advanced
history, cursor editing, tab completion and hints are not provided. A completed
human command is queued while another command runs (four waiting lines); queue
overflow is reported visibly. Input typed while a command runs is held without
echo and shown again when the command returns. A `dongle usb-management`
command received while busy is rejected as BUSY.

The Stage 6D browser path must be deliberately selected as `stage6d` by its
caller. It sends `GS` (byte `0x1d`) followed by `DMCON/1 RESERVE <host nonce>`,
echoes the board's fresh challenge in `GS DMCON/1 ACTIVATE <host nonce> <challenge>`, then waits for the
existing READY before sending the unchanged DMUSB negotiation. A fresh device
challenge is single-use and expires after 1500 ms. BUSY at either phase ends
that attempt without negotiation or automatic replay. Callers must select
`legacy-v2` explicitly to use the older prompt and command path; an unspecified
firmware mode sends no bytes.

At the explicit reservation marker, an unfinished human line is cleared. On
normal CLOSE, input coalesced after a valid RELEASE line is handed back to the
console reader. On abnormal management return, the reader discards input until
250 ms of quiet, capped at one second or 4096 bytes, then flushes data still
queued in the UART RX buffer before resuming. This may discard human input
during that recovery window. Data arriving after the cap or
window is outside the resynchronization guarantee; no arbitrary late-byte or
instant host-timeout revocation guarantee is claimed. These input-loss and
timing bounds need physical confirmation on normal operation and actual RCP
fault hold.

The admission state machine has a production-source C11 test with ASan/UBSan:

```sh
TEST_DIR=$(mktemp -d)
zig cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iexamples/common/thread_border_router/include \
  examples/common/thread_border_router/tests/dongle_m_console_admission_test.c \
  examples/common/thread_border_router/src/dongle_m_console_admission.c \
  -o "$TEST_DIR/dongle-m-admission-test" && "$TEST_DIR/dongle-m-admission-test"
```

## Management worker harness

The management host harness compiles the production management module and codec
with simulated UART, RTOS and logging interfaces. It requires an existing
ESP-IDF checkout for cJSON and a C11 compiler; it does not execute on an ESP32.
For example, with `IDF_PATH` and `CC` set:

```sh
$CC -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iexamples/common/thread_border_router/tests/usb_management_stubs \
  -Iexamples/common/thread_border_router/include \
  -Icomponents/dongle_m_usb_protocol/include -I"$IDF_PATH/components/json/cJSON" \
  examples/common/thread_border_router/tests/dongle_m_usb_management_host_test.c \
  components/dongle_m_usb_protocol/src/dongle_usb_codec.c \
  "$IDF_PATH/components/json/cJSON/cJSON.c" -lm -o /tmp/dongle-m-usb-test
/tmp/dongle-m-usb-test
```
