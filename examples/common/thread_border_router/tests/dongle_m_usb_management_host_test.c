/* Host execution of the production management module with simulated UART and RTOS. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../src/dongle_m_usb_management.c"
#include "dongle_m_embedded_rcp.h"

static uint8_t input_data[8192], output_data[16384];
static size_t in_len, in_pos, out_len;
static unsigned ticks;
static int fail_write, fail_task, fail_semaphore, done, inject_output, inside_write, restart_count;
static bool rcp_active;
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
    if (fail_task) return 0;
    fn(arg);
    return pdPASS;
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
void esp_restart(void) { restart_count++; }
uint32_t esp_random(void) { return 0; }
bool dongle_m_settings_add_rcp_status(cJSON *o) { (void)o; return true; }
bool dongle_m_settings_in_rcp_fault_hold(void) { return false; }
bool dongle_m_settings_rcp_update_active(void) { return rcp_active; }
bool dongle_m_rcp_manager_mutation_begin(void) { return !rcp_active; }
void dongle_m_rcp_manager_mutation_end(void) {}
bool dongle_m_settings_add_usb_readonly(cJSON *o) { (void)o; return true; }
const dongle_m_embedded_rcp_t *dongle_m_embedded_rcp_get(void) { return NULL; }
const char *dongle_m_network_state_name(void) { return "provisioning"; }
static unsigned rcp_request_calls;
esp_err_t dongle_m_settings_request_rcp_update(void) { rcp_request_calls++; return ESP_OK; }
static unsigned restore_calls;
static esp_err_t dataset_get_error;
static esp_err_t dataset_set_error;
static unsigned dataset_set_calls;
esp_err_t esp_br_settings_management_set(const cJSON *changes, cJSON *result, cJSON *errors) { (void)changes; (void)errors; return cJSON_AddBoolToObject(result, "saved", true) ? ESP_OK : ESP_FAIL; }
esp_err_t esp_br_settings_management_wifi_get(cJSON *result) { return cJSON_AddBoolToObject(result, "configured", true) ? ESP_OK : ESP_FAIL; }
esp_err_t esp_br_settings_management_wifi_set(const cJSON *request, cJSON *result) { (void)request; return cJSON_AddBoolToObject(result, "restart_required", true) ? ESP_OK : ESP_FAIL; }
esp_err_t esp_br_settings_management_dataset_get(cJSON *result) { return dataset_get_error == ESP_OK && cJSON_AddBoolToObject(result, "present", true) ? ESP_OK : dataset_get_error; }
esp_err_t esp_br_settings_management_dataset_set(const cJSON *request, cJSON *result) { (void)request; dataset_set_calls++; if (dataset_set_error != ESP_OK) return dataset_set_error; return cJSON_AddStringToObject(result, "status", "applied") ? ESP_OK : ESP_FAIL; }
esp_err_t esp_br_settings_management_backup(bool device, bool settings, bool wifi, bool dataset, cJSON **backup) {
    (void)device; (void)settings; (void)wifi; (void)dataset;
    *backup = cJSON_CreateObject(); cJSON_AddStringToObject(*backup, "format", "dongle-m-backup");
    cJSON_AddNumberToObject(*backup, "version", 1); cJSON_AddStringToObject(*backup, "padding", (char[3001]){[0 ... 2999] = 'x'});
    return ESP_OK;
}
esp_err_t esp_br_settings_management_backup_availability(cJSON *result) { (void)result; return ESP_OK; }
esp_err_t esp_br_settings_management_restore_readiness(cJSON *result) { (void)result; return ESP_OK; }
esp_err_t test_production_restore_json(const char *json, size_t length, cJSON **response);
esp_err_t esp_br_settings_management_restore_json(const char *json, size_t length, cJSON **response) {
    assert(length > 2048 && json[length] == '\0'); restore_calls++;
    return test_production_restore_json(json, length, response);
}
static void reset(void) { clear_transfer(); in_len = in_pos = out_len = ticks = 0; fail_write = fail_task = fail_semaphore = done = inject_output = inside_write = restart_count = 0; rcp_active = false; s_restart_after_session = false; hook = NULL; allocations = 0; fail_at = 0; restore_calls = dataset_set_calls = rcp_request_calls = 0; dataset_get_error = ESP_OK; dataset_set_error = ESP_OK; }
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

static void test_incomplete_restore_is_discarded_on_session_close(void) {
    reset(); append(neg); frame(hello);
    const uint8_t total[] = {'{', '}', 'x', 'x'};
    const uint8_t first[] = {'{', '}'};
    char begin[256], chunk[320];
    snprintf(begin, sizeof(begin),
        "{\"v\":1,\"type\":\"request\",\"request_id\":1,\"session_id\":\"0000000000000000\",\"operation\":\"restore.begin\",\"payload\":{\"total_bytes\":4,\"crc32\":%u}}",
        dongle_usb_crc32(total, sizeof(total)));
    snprintf(chunk, sizeof(chunk),
        "{\"v\":1,\"type\":\"request\",\"request_id\":2,\"session_id\":\"0000000000000000\",\"operation\":\"restore.chunk\",\"payload\":{\"offset\":0,\"sequence\":0,\"crc32\":%u,\"data_hex\":\"7b7d\"}}",
        dongle_usb_crc32(first, sizeof(first)));
    frame(begin); frame(chunk);
    frame("{\"v\":1,\"type\":\"close\",\"session_id\":\"0000000000000000\",\"payload\":{}}");
    append(release);
    assert(dongle_m_usb_management_command() == ESP_OK);
    assert(restore_calls == 0);
    assert(s_transfer.bytes == NULL);
}
static void test_capabilities(void) {
    reset(); cJSON *result = cJSON_CreateObject(); assert(result && add_capabilities(result));
    const char *disabled[] = {"firmware_flash"};
    const char *enabled[] = {"device_info", "capabilities", "rcp_status", "settings_read", "settings_write", "backup", "restore"};
    for (size_t i = 0; i < sizeof(enabled) / sizeof(enabled[0]); i++) assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, enabled[i])));
    for (size_t i = 0; i < sizeof(disabled) / sizeof(disabled[0]); i++) assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(result, disabled[i])));
    cJSON_Delete(result);
    cJSON *request = cJSON_Parse("{\"request_id\":1,\"operation\":\"rcp.request_update\"}"); assert(request);
    uint32_t previous = 0; assert(handle_request(request, "0000000000000000", &previous) == ESP_OK); cJSON_Delete(request);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t n = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &n) == DONGLE_USB_CODEC_OK);
    decoded[n] = 0; assert(strstr((char *)decoded, "restart_after_close"));
    assert(s_restart_after_session);
}

static void test_explicit_rcp_update_restarts_only_after_orderly_session_release(void) {
    reset(); append(neg); frame(hello);
    frame("{\"v\":1,\"type\":\"request\",\"request_id\":1,\"session_id\":\"0000000000000000\",\"operation\":\"rcp.request_update\",\"payload\":{}}");
    assert(restart_count == 0);
    frame("{\"v\":1,\"type\":\"close\",\"session_id\":\"0000000000000000\",\"payload\":{}}"); append(release);
    assert(dongle_m_usb_management_command() == ESP_OK);
    assert(output_contains("DMUSB/1 CONSOLE\r\n"));
    assert(restart_count == 1);
}

static void test_active_rcp_programming_rejects_browser_mutations_and_restart(void) {
    reset(); rcp_active = true; uint32_t last_id = 0;
    const char *operations[] = {"device.restart_after_close", "settings.set", "wifi.set", "dataset.set", "restore.commit", "rcp.request_update"};
    for (unsigned i = 0; i < sizeof(operations) / sizeof(operations[0]); i++) {
        char json[192];
        snprintf(json, sizeof(json), "{\"request_id\":%u,\"operation\":\"%s\",\"payload\":{}}", i + 1, operations[i]);
        cJSON *request = cJSON_Parse(json); assert(request);
        assert(handle_request(request, "0123456789abcdef", &last_id) == ESP_OK); cJSON_Delete(request);
    }
    assert(output_contains("RCP_UPDATE_ACTIVE"));
    assert(!s_restart_after_session && restart_count == 0);
    assert(restore_calls == 0 && dataset_set_calls == 0 && rcp_request_calls == 0);
}

static void test_dataset_fault_hold_error_is_explicit(void) {
    reset(); dataset_get_error = ESP_ERR_INVALID_STATE; uint32_t last_id = 0;
    cJSON *request = cJSON_Parse("{\"request_id\":1,\"operation\":\"dataset.get\",\"payload\":{}}"); assert(request);
    assert(handle_request(request, "0123456789abcdef", &last_id) == ESP_OK); cJSON_Delete(request);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t length = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &length) == DONGLE_USB_CODEC_OK);
    decoded[length] = 0; assert(strstr((const char *)decoded, "THREAD_UNAVAILABLE"));
}

static void test_dataset_set_fault_hold_rejection_keeps_request_session_usable(void) {
    reset(); dataset_set_error = ESP_ERR_INVALID_STATE; uint32_t last_id = 0;
    cJSON *request = cJSON_Parse("{\"request_id\":1,\"operation\":\"dataset.set\",\"payload\":{\"tlvs\":\"010203\"}}"); assert(request);
    assert(handle_request(request, "0123456789abcdef", &last_id) == ESP_OK); cJSON_Delete(request);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t length = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &length) == DONGLE_USB_CODEC_OK);
    decoded[length] = 0; assert(strstr((const char *)decoded, "THREAD_UNAVAILABLE"));

    out_len = 0;
    request = cJSON_Parse("{\"request_id\":2,\"operation\":\"settings.get\",\"payload\":{}}"); assert(request);
    assert(handle_request(request, "0123456789abcdef", &last_id) == ESP_OK); cJSON_Delete(request);
    length = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &length) == DONGLE_USB_CODEC_OK);
    decoded[length] = 0; assert(strstr((const char *)decoded, "\"ok\":true"));
}

static void test_error_response_keeps_structured_service_result(void) {
    reset();
    cJSON *result = cJSON_CreateObject();
    cJSON *error = cJSON_CreateObject();
    assert(cJSON_AddStringToObject(result, "outcome", "partial_or_unknown"));
    assert(cJSON_AddStringToObject(error, "code", "OPERATION_FAILED"));
    assert(send_response(1, "0123456789abcdef", result, error) == ESP_OK);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t length = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &length) == DONGLE_USB_CODEC_OK);
    decoded[length] = 0;
    cJSON *response = cJSON_Parse((const char *)decoded); assert(response);
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(response, "payload");
    assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "ok")));
    assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(payload, "result"), "outcome")), "partial_or_unknown") == 0);
    assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(payload, "error"), "code")), "OPERATION_FAILED") == 0);
    cJSON_Delete(response);
}

static uint32_t rpc_id, last_rpc_id;
static cJSON *rpc(const char *operation, cJSON *payload)
{
    cJSON *request = cJSON_CreateObject();
    cJSON_AddNumberToObject(request, "request_id", ++rpc_id);
    cJSON_AddStringToObject(request, "operation", operation);
    cJSON_AddItemToObject(request, "payload", payload ? payload : cJSON_CreateObject());
    out_len = 0;
    assert(handle_request(request, "0123456789abcdef", &last_rpc_id) == ESP_OK);
    secure_delete_json(request);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1]; size_t length = 0;
    assert(dongle_usb_decode(output_data, out_len, decoded, DONGLE_USB_JSON_MAX, &length) == DONGLE_USB_CODEC_OK);
    decoded[length] = 0;
    cJSON *response = cJSON_Parse((const char *)decoded); memset(decoded, 0, sizeof(decoded));
    assert(response);
    cJSON *response_payload = cJSON_GetObjectItemCaseSensitive(response, "payload");
    const cJSON *item = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(response_payload, "ok"))
                            ? cJSON_GetObjectItemCaseSensitive(response_payload, "result")
                            : cJSON_GetObjectItemCaseSensitive(response_payload, "error");
    cJSON *payload_result = cJSON_Duplicate(item, true);
    cJSON_Delete(response);
    assert(payload_result);
    return payload_result;
}

static void test_bulk_backup_and_restore_transfers(void)
{
    reset(); rpc_id = last_rpc_id = 0;
    cJSON *sections = cJSON_CreateObject(); cJSON_AddBoolToObject(sections, "device", true);
    cJSON_AddBoolToObject(sections, "advanced_thread", true);
    cJSON *begin_payload = cJSON_CreateObject(); cJSON_AddItemToObject(begin_payload, "sections", sections);
    cJSON *begin = rpc("backup.begin", begin_payload);
    uint32_t total = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(begin, "total_bytes"));
    uint32_t whole_crc = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(begin, "crc32"));
    assert(total > DONGLE_USB_JSON_MAX && total <= USB_BACKUP_MAX_BYTES);
    uint8_t *downloaded = malloc((size_t)total + 1); assert(downloaded);
    uint32_t offset = 0, sequence = 0;
    while (offset < total) {
        uint32_t count = total - offset > USB_BACKUP_CHUNK_BYTES ? USB_BACKUP_CHUNK_BYTES : total - offset;
        cJSON *payload = cJSON_CreateObject(); cJSON_AddNumberToObject(payload, "offset", offset);
        cJSON_AddNumberToObject(payload, "sequence", sequence); cJSON_AddNumberToObject(payload, "length", count);
        cJSON *part = rpc("backup.read", payload);
        const char *hex = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(part, "data_hex")); assert(hex && strlen(hex) == count * 2);
        for (uint32_t i = 0; i < count; i++) { int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]); assert(hi >= 0 && lo >= 0); downloaded[offset + i] = (uint8_t)((hi << 4) | lo); }
        assert(dongle_usb_crc32(downloaded + offset, count) == (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(part, "crc32")));
        offset += count; sequence++; cJSON_Delete(part);
    }
    assert(dongle_usb_crc32(downloaded, total) == whole_crc); downloaded[total] = 0;
    cJSON *parsed_backup = cJSON_ParseWithLength((const char *)downloaded, total); assert(parsed_backup);
    assert(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(parsed_backup, "padding")));
    cJSON_Delete(parsed_backup); free(downloaded); cJSON_Delete(begin);

    char *restore_json = malloc(4096); assert(restore_json);
    strcpy(restore_json, "{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"device\":{\"netmode\":\"auto\",\"hostname\":\"mesh-node\"},\"advanced_thread\":{\"router_eligible\":true},\"wifi\":{\"included\":true,\"ssid\":\"ThreadNet\",\"password\":\"not-a-real-secret\"},\"active_thread_dataset\":{\"included\":false}},\"padding\":\"");
    size_t json_length = strlen(restore_json); memset(restore_json + json_length, 'z', 2900); json_length += 2900;
    restore_json[json_length++] = '"'; restore_json[json_length++] = '}'; restore_json[json_length] = '\0';
    cJSON *upload = cJSON_CreateObject(); cJSON_AddNumberToObject(upload, "total_bytes", json_length);
    cJSON_AddNumberToObject(upload, "crc32", dongle_usb_crc32((const uint8_t *)restore_json, json_length));
    cJSON *accepted = rpc("restore.begin", upload); assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(accepted, "ready"))); cJSON_Delete(accepted);
    offset = 0; sequence = 0;
    while (offset < json_length) {
        size_t count = json_length - offset > USB_BACKUP_CHUNK_BYTES ? USB_BACKUP_CHUNK_BYTES : json_length - offset;
        char hex[USB_BACKUP_CHUNK_BYTES * 2 + 1]; static const char digits[] = "0123456789abcdef";
        for (size_t i = 0; i < count; i++) { uint8_t byte = (uint8_t)restore_json[offset + i]; hex[i * 2] = digits[byte >> 4]; hex[i * 2 + 1] = digits[byte & 15]; }
        hex[count * 2] = 0;
        cJSON *payload = cJSON_CreateObject(); cJSON_AddNumberToObject(payload, "offset", offset);
        cJSON_AddNumberToObject(payload, "sequence", sequence); cJSON_AddNumberToObject(payload, "crc32", dongle_usb_crc32((const uint8_t *)restore_json + offset, count));
        cJSON_AddStringToObject(payload, "data_hex", hex);
        cJSON *result = rpc("restore.chunk", payload); cJSON_Delete(result);
        offset += (uint32_t)count; sequence++;
    }
    cJSON *committed = rpc("restore.commit", cJSON_CreateObject());
    const cJSON *service_response = cJSON_GetObjectItemCaseSensitive(committed, "restore");
    assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(service_response, "error")) == 0);
    assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(service_response, "result"), "outcome")), "applied") == 0);
    cJSON_Delete(committed); assert(restore_calls == 1); memset(restore_json, 0, 4096); free(restore_json);
    cJSON *second_commit = rpc("restore.commit", cJSON_CreateObject()); cJSON_Delete(second_commit);
    assert(restore_calls == 1);
}

static void test_transfer_invalid_offset_and_timeout_abort_staging(void)
{
    reset(); rpc_id = last_rpc_id = 0;
    cJSON *begin = rpc("backup.begin", cJSON_CreateObject()); cJSON_Delete(begin);
    cJSON *bad = cJSON_CreateObject(); cJSON_AddNumberToObject(bad, "offset", 1);
    cJSON_AddNumberToObject(bad, "sequence", 0); cJSON_AddNumberToObject(bad, "length", 1);
    cJSON *failure = rpc("backup.read", bad); cJSON_Delete(failure); assert(s_transfer.bytes == NULL);
    begin = rpc("backup.begin", cJSON_CreateObject()); cJSON_Delete(begin);
    ticks += pdMS_TO_TICKS(USB_TRANSFER_IDLE_TIMEOUT_MS + 1);
    failure = rpc("backup.read", cJSON_CreateObject()); cJSON_Delete(failure); assert(s_transfer.bytes == NULL);
}
static void test_failures(void) {
    reset(); fail_task = 1; assert(dongle_m_usb_management_command() == ESP_ERR_NO_MEM); assert(!s_command_running);
    reset(); fail_semaphore = 1; assert(dongle_m_usb_management_command() == ESP_ERR_NO_MEM); assert(!s_command_running);
    reset(); fail_write = 1; assert(dongle_m_usb_management_command() == ESP_FAIL); assert(!s_output_active && !s_command_running && hook == NULL);
    cJSON_Hooks hooks = {test_malloc, test_free}; cJSON_InitHooks(&hooks);
    for (size_t i = 1; i < 25; i++) { reset(); append(neg); frame(hello); fail_at = i; esp_err_t err = dongle_m_usb_management_command(); assert(err != ESP_OK); assert(!s_output_active && !s_command_running && hook == NULL); }
    cJSON_InitHooks(NULL);
}
int main(void) { test_hello(); test_incomplete_restore_is_discarded_on_session_close(); test_capabilities(); test_explicit_rcp_update_restarts_only_after_orderly_session_release(); test_active_rcp_programming_rejects_browser_mutations_and_restart(); test_dataset_fault_hold_error_is_explicit(); test_dataset_set_fault_hold_rejection_keeps_request_session_usable(); test_error_response_keeps_structured_service_result(); test_bulk_backup_and_restore_transfers(); test_transfer_invalid_offset_and_timeout_abort_staging(); test_failures(); puts("management firmware host tests passed"); return 0; }
