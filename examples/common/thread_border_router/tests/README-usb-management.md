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
