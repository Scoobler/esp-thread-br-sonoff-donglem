/* Host execution of the production management module with simulated UART and RTOS. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../src/dongle_m_usb_management.c"

static uint8_t input_data[8192], output_data[16384];
static size_t in_len, in_pos, out_len;
static unsigned ticks;
static int fail_write, fail_task, fail_semaphore, done, inject_output, inside_write;
static int cli_output(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int n = __wrap_vprintf(fmt, ap); va_end(ap); return n; }
static vprintf_like_t hook;
static size_t allocations, fail_at;
static void *test_malloc(size_t n) { if (++allocations == fail_at) return NULL; return malloc(n); }
static void test_free(void *p) { free(p); }
int __real_vprintf(const char *fmt, va_list ap) { return vfprintf(stderr, fmt, ap); }
int uart_write_bytes(int uart, const void *data, size_t length) {
    assert(uart == 0); assert(!inside_write); if (fail_write) return -1;
    inside_write = 1;
    if (inject_output && length && ((const uint8_t *)data)[0] != 'D') { inject_output = 0; assert(cli_output("async %d", 7) == 7); }
    inside_write = 0;
    assert(out_len + length <= sizeof(output_data)); memcpy(output_data + out_len, data, length); out_len += length; return (int)length;
}
int uart_read_bytes(int uart, void *data, size_t length, unsigned timeout) {
    assert(uart == 0); ticks += timeout ? timeout : 1;
    size_t n = in_len - in_pos; if (n > length) n = length;
    memcpy(data, input_data + in_pos, n); in_pos += n; return (int)n;
}
bool uart_is_driver_installed(int uart) { return uart == 0; }
int uart_wait_tx_done(int uart, unsigned timeout) { (void)uart; (void)timeout; return ESP_OK; }
TickType_t xTaskGetTickCount(void) { return ticks; }
void vTaskDelay(unsigned n) { ticks += n; }
UBaseType_t uxTaskGetStackHighWaterMark(void *p) { (void)p; return 4096; }
int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned priority, void *handle) {
    (void)name; (void)priority; (void)handle; assert(stack == USB_TASK_STACK_BYTES);
    if (fail_task) return 0; fn(arg); return pdPASS;
}
void vTaskDelete(void *p) { (void)p; }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { done = 0; return fail_semaphore ? NULL : &done; }
int xSemaphoreTake(SemaphoreHandle_t sem, unsigned t) { (void)t; assert(sem == &done && done); return pdTRUE; }
int xSemaphoreGive(SemaphoreHandle_t sem) { assert(sem == &done); done = 1; return pdTRUE; }
void vSemaphoreDelete(SemaphoreHandle_t sem) { assert(sem == &done); }
vprintf_like_t esp_log_set_vprintf(vprintf_like_t value) { vprintf_like_t previous = hook; hook = value; return previous; }
const char *esp_err_to_name(esp_err_t e) { (void)e; return "test"; }
const esp_app_desc_t *esp_app_get_description(void) { return NULL; }
const char *esp_get_idf_version(void) { return "test"; }
unsigned esp_get_free_heap_size(void) { return 1000; }
uint32_t esp_random(void) { return 0; }
bool dongle_m_settings_add_rcp_status(cJSON *o) { (void)o; return true; }
bool dongle_m_settings_add_usb_readonly(cJSON *o) { (void)o; return true; }
static void reset(void) { in_len = in_pos = out_len = ticks = 0; fail_write = fail_task = fail_semaphore = done = inject_output = inside_write = 0; hook = NULL; allocations = 0; fail_at = 0; }
static void append(const char *s) { size_t n = strlen(s); memcpy(input_data + in_len, s, n); in_len += n; }
static void frame(const char *s) { size_t n = 0; assert(dongle_usb_encode((const uint8_t *)s, strlen(s), input_data + in_len, sizeof(input_data) - in_len, &n) == DONGLE_USB_CODEC_OK); in_len += n; }
static bool output_contains(const char *text) { size_t n = strlen(text); for (size_t i = 0; i + n <= out_len; i++) if (!memcmp(output_data + i, text, n)) return true; return false; }
static const char *neg = "DMUSB/1 NEGOTIATE 0123456789abcdef0123456789abcdef\r\n";
static const char *hello = "{\"v\":1,\"type\":\"hello\",\"request_id\":0,\"payload\":{\"min_version\":1,\"max_version\":1}}";
static const char *release = "DMUSB/1 RELEASE 0000000000000000\r\n";
static void test_hello(void) {
    reset(); append(neg); assert(dongle_m_usb_management_command() == ESP_ERR_TIMEOUT);
    assert(out_len == strlen("DMUSB/1 READY\r\nDMUSB/1 ACK 0123456789abcdef0123456789abcdef\r\n"));
    reset(); append(neg); frame("{\"v\":1,\"type\":\"request\",\"request_id\":0,\"payload\":{}}");
    assert(dongle_m_usb_management_command() == ESP_ERR_INVALID_ARG);
    reset(); append(neg); frame(hello); frame("{\"v\":1,\"type\":\"close\",\"session_id\":\"0000000000000000\",\"payload\":{}}"); append(release); append("version\r\n");
    inject_output = 1;
    assert(dongle_m_usb_management_command() == ESP_OK); assert(!s_command_running && !s_output_active && hook == NULL);
    const char *prefix = "DMUSB/1 READY\r\nDMUSB/1 ACK 0123456789abcdef0123456789abcdef\r\n";
    assert(!memcmp(output_data, prefix, strlen(prefix)));
    size_t start = strlen(prefix), end = start; while (end < out_len && output_data[end]) end++;
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t n = 0;
    assert(end < out_len && dongle_usb_decode(output_data + start, end - start + 1, decoded, DONGLE_USB_JSON_MAX, &n) == DONGLE_USB_CODEC_OK);
    decoded[n] = 0; assert(strstr((char *)decoded, "\"type\":\"hello_ack\""));
    assert(output_contains("DMUSB/1 IDLE 0000000000000000\r\n"));
    assert(output_contains("DMUSB/1 CONSOLE\r\n"));
    uint8_t console_input[32] = {0};
    size_t console_input_length = dongle_m_usb_management_take_console_input(console_input, sizeof(console_input));
    assert(console_input_length == strlen("version\r\n"));
    assert(memcmp(console_input, "version\r\n", console_input_length) == 0);
    assert(dongle_m_usb_management_take_console_input(console_input, sizeof(console_input)) == 0);
}
static void test_capabilities(void) {
    reset(); cJSON *result = cJSON_CreateObject(); assert(result && add_capabilities(result));
    const char *enabled[] = {"device_info", "capabilities", "rcp_status", "settings_read"};
    const char *disabled[] = {"settings_write", "backup", "restore", "rcp_update", "firmware_flash"};
    for (size_t i = 0; i < sizeof(enabled) / sizeof(enabled[0]); i++) assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, enabled[i])));
    for (size_t i = 0; i < sizeof(disabled) / sizeof(disabled[0]); i++) assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(result, disabled[i])));
    cJSON_Delete(result);
    cJSON *request = cJSON_Parse("{\"request_id\":1,\"operation\":\"rcp.update\"}"); assert(request);
    uint32_t previous = 0; assert(handle_request(request, "0000000000000000", &previous) == ESP_OK); cJSON_Delete(request);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t n = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &n) == DONGLE_USB_CODEC_OK);
    decoded[n] = 0; assert(strstr((char *)decoded, "UNSUPPORTED_OPERATION"));
}
static void test_failures(void) {
    reset(); fail_task = 1; assert(dongle_m_usb_management_command() == ESP_ERR_NO_MEM); assert(!s_command_running);
    reset(); fail_semaphore = 1; assert(dongle_m_usb_management_command() == ESP_ERR_NO_MEM); assert(!s_command_running);
    reset(); fail_write = 1; assert(dongle_m_usb_management_command() == ESP_FAIL); assert(!s_output_active && !s_command_running && hook == NULL);
    cJSON_Hooks hooks = {test_malloc, test_free}; cJSON_InitHooks(&hooks);
    for (size_t i = 1; i < 25; i++) { reset(); append(neg); frame(hello); fail_at = i; esp_err_t err = dongle_m_usb_management_command(); assert(err != ESP_OK); assert(!s_output_active && !s_command_running && hook == NULL); }
    cJSON_InitHooks(NULL);
}
int main(void) { test_hello(); test_capabilities(); test_failures(); puts("management firmware host tests passed"); return 0; }
