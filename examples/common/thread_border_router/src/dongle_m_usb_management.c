#include "dongle_m_usb_management.h"

#include <stdarg.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_log_write.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "dongle_m_rcp_manager.h"
#include "dongle_m_settings.h"
#include "dongle_usb_codec.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#define TAG "dongle_m_usb"
#define USB_UART UART_NUM_0
#define USB_NEGOTIATION_TIMEOUT_MS 2000
#define USB_SESSION_IDLE_TIMEOUT_MS 6000
#define USB_HEARTBEAT_INTERVAL_MS 2000
#define USB_READ_TIMEOUT_MS 20
#define USB_LINE_MAX 80
#define USB_LOG_RECORD_MAX 512
#define USB_LOG_RECORDS 6
#define USB_CONTROL_WRITE_BUDGET_MS 200
#define USB_RESIDUAL_DRAIN_MS 20
#define USB_RESIDUAL_DRAIN_MAX DONGLE_USB_WIRE_MAX

typedef struct {
    char records[USB_LOG_RECORDS][USB_LOG_RECORD_MAX];
    size_t lengths[USB_LOG_RECORDS];
    size_t head;
    size_t count;
    portMUX_TYPE mux;
} log_queue_t;

static log_queue_t s_logs = {.mux = portMUX_INITIALIZER_UNLOCKED};
static vprintf_like_t s_previous_vprintf;
static bool s_output_active;
static bool s_session_active;
static SemaphoreHandle_t s_output_mutex;

static esp_err_t write_bytes(const uint8_t *data, size_t length)
{
    if (s_output_mutex == NULL || xSemaphoreTake(s_output_mutex, pdMS_TO_TICKS(USB_CONTROL_WRITE_BUDGET_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    /* Use the UART VFS path so its public TX lock serializes management
     * frames with console/stdout output while this command owns the session. */
    ssize_t written = write(STDOUT_FILENO, data, length);
    xSemaphoreGive(s_output_mutex);
    return written == (ssize_t)length ? ESP_OK : ESP_FAIL;
}

static int usb_vprintf(const char *format, va_list args)
{
    char record[USB_LOG_RECORD_MAX];
    va_list copy;
    va_copy(copy, args);
    int length = vsnprintf(record, sizeof(record), format, copy);
    va_end(copy);
    if (length < 0) return length;
    size_t stored = (size_t)length < sizeof(record) - 1 ? (size_t)length : sizeof(record) - 1;
    if (!s_output_active) {
        if (s_previous_vprintf) return s_previous_vprintf(format, args);
        return length;
    }
    taskENTER_CRITICAL(&s_logs.mux);
    if (s_logs.count == USB_LOG_RECORDS) {
        s_logs.head = (s_logs.head + 1) % USB_LOG_RECORDS;
        s_logs.count--;
    }
    size_t slot = (s_logs.head + s_logs.count) % USB_LOG_RECORDS;
    memcpy(s_logs.records[slot], record, stored);
    s_logs.lengths[slot] = stored;
    s_logs.count++;
    taskEXIT_CRITICAL(&s_logs.mux);
    return length;
}

static bool pop_log(char *record, size_t *length)
{
    bool available = false;
    taskENTER_CRITICAL(&s_logs.mux);
    if (s_logs.count != 0) {
        memcpy(record, s_logs.records[s_logs.head], s_logs.lengths[s_logs.head]);
        *length = s_logs.lengths[s_logs.head];
        s_logs.head = (s_logs.head + 1) % USB_LOG_RECORDS;
        s_logs.count--;
        available = true;
    }
    taskEXIT_CRITICAL(&s_logs.mux);
    return available;
}

static bool nonce_valid(const char *nonce)
{
    for (size_t i = 0; i < 32; i++) {
        char c = nonce[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return nonce[32] == '\0';
}

static bool parse_negotiation(const char *line, char nonce[33])
{
    static const char prefix[] = "DMUSB/1 NEGOTIATE ";
    size_t prefix_length = sizeof(prefix) - 1;
    size_t length = strlen(line);
    if (length != prefix_length + 32 + 2 || strncmp(line, prefix, prefix_length) != 0 || line[length - 2] != '\r' ||
        line[length - 1] != '\n') {
        return false;
    }
    memcpy(nonce, line + prefix_length, 32);
    nonce[32] = '\0';
    return nonce_valid(nonce);
}

static esp_err_t write_text(const char *text)
{
    return write_bytes((const uint8_t *)text, strlen(text));
}

static esp_err_t send_json(const cJSON *object)
{
    char *text = cJSON_PrintUnformatted(object);
    if (!text) return ESP_ERR_NO_MEM;
    uint8_t wire[DONGLE_USB_WIRE_MAX];
    size_t wire_length = 0;
    dongle_usb_codec_error_t codec = dongle_usb_encode((const uint8_t *)text, strlen(text), wire, sizeof(wire), &wire_length);
    cJSON_free(text);
    if (codec != DONGLE_USB_CODEC_OK) return ESP_ERR_INVALID_SIZE;
    return write_bytes(wire, wire_length);
}

static esp_err_t send_response(uint32_t request_id, const char *session_id, cJSON *result, cJSON *error)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddNumberToObject(root, "v", 1);
    cJSON_AddStringToObject(root, "type", "response");
    cJSON_AddNumberToObject(root, "request_id", request_id);
    cJSON_AddStringToObject(root, "session_id", session_id);
    cJSON *payload = cJSON_AddObjectToObject(root, "payload");
    if (error) { cJSON_AddBoolToObject(payload, "ok", false); cJSON_AddItemToObject(payload, "error", error); }
    else { cJSON_AddBoolToObject(payload, "ok", true); cJSON_AddItemToObject(payload, "result", result ? result : cJSON_CreateObject()); }
    esp_err_t err = send_json(root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t send_error(uint32_t request_id, const char *session_id, const char *code, bool retryable)
{
    cJSON *error = cJSON_CreateObject();
    if (!error) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", code);
    cJSON_AddBoolToObject(error, "retryable", retryable);
    return send_response(request_id, session_id, NULL, error);
}

static esp_err_t send_heartbeat_ack(const char *session_id)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddNumberToObject(root, "v", 1);
    cJSON_AddStringToObject(root, "type", "heartbeat_ack");
    cJSON_AddNumberToObject(root, "request_id", 0);
    cJSON_AddStringToObject(root, "session_id", session_id);
    cJSON_AddItemToObject(root, "payload", cJSON_CreateObject());
    esp_err_t err = send_json(root); cJSON_Delete(root); return err;
}

static esp_err_t send_event_log(const char *record, size_t length)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddNumberToObject(root, "v", 1);
    cJSON_AddStringToObject(root, "type", "log");
    cJSON_AddNumberToObject(root, "request_id", 0);
    cJSON *payload = cJSON_AddObjectToObject(root, "payload");
    cJSON_AddStringToObject(payload, "text", "");
    char text[USB_LOG_RECORD_MAX];
    size_t copy_length = length < sizeof(text) - 1 ? length : sizeof(text) - 1;
    memcpy(text, record, copy_length);
    text[copy_length] = '\0';
    cJSON_ReplaceItemInObject(payload, "text", cJSON_CreateString(text));
    esp_err_t err = send_json(root); cJSON_Delete(root); return err;
}

static void add_info(cJSON *result)
{
    const esp_app_desc_t *app = esp_app_get_description();
    cJSON_AddStringToObject(result, "product", "sonoff-dongle-m");
    cJSON_AddStringToObject(result, "chip", "ESP32");
    cJSON_AddStringToObject(result, "firmware_version", app ? app->version : "unknown");
    cJSON_AddStringToObject(result, "idf_version", esp_get_idf_version());
    cJSON_AddNumberToObject(result, "free_heap", esp_get_free_heap_size());
}

static void add_capabilities(cJSON *result)
{
    cJSON_AddBoolToObject(result, "device_info", true);
    cJSON_AddBoolToObject(result, "capabilities", true);
    cJSON_AddBoolToObject(result, "rcp_status", true);
    cJSON_AddBoolToObject(result, "settings_read", true);
    cJSON_AddBoolToObject(result, "settings_write", false);
    cJSON_AddBoolToObject(result, "backup", false);
    cJSON_AddBoolToObject(result, "restore", false);
    cJSON_AddBoolToObject(result, "rcp_update", false);
    cJSON_AddBoolToObject(result, "firmware_flash", false);
}

static bool request_id_valid(const cJSON *item, uint32_t previous, uint32_t *id)
{
    if (!cJSON_IsNumber(item) || item->valuedouble < 1 || item->valuedouble > UINT32_MAX ||
        item->valuedouble != (double)(uint32_t)item->valuedouble) return false;
    *id = (uint32_t)item->valuedouble;
    return *id > previous;
}

static esp_err_t handle_request(const cJSON *root, const char *session_id, uint32_t *last_request_id)
{
    const cJSON *request_id = cJSON_GetObjectItemCaseSensitive(root, "request_id");
    uint32_t id;
    if (!request_id_valid(request_id, *last_request_id, &id)) return send_error(0, session_id, "DUPLICATE_REQUEST_ID", false);
    *last_request_id = id;
    const cJSON *operation = cJSON_GetObjectItemCaseSensitive(root, "operation");
    if (!cJSON_IsString(operation)) return send_error(id, session_id, "INVALID_ARGUMENT", false);
    cJSON *result = cJSON_CreateObject();
    if (!result) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    if (strcmp(operation->valuestring, "device.get_info") == 0) add_info(result);
    else if (strcmp(operation->valuestring, "capabilities.get") == 0) add_capabilities(result);
    else if (strcmp(operation->valuestring, "rcp.get_status") == 0) dongle_m_settings_add_rcp_status(result);
    else if (strcmp(operation->valuestring, "settings.get") == 0) dongle_m_settings_add_usb_readonly(result);
    else { cJSON_Delete(result); return send_error(id, session_id, "UNSUPPORTED_OPERATION", false); }
    err = send_response(id, session_id, result, NULL);
    cJSON_Delete(result);
    return err;
}

static esp_err_t run_session(const char *session_id)
{
    uint8_t input[128], frame[DONGLE_USB_WIRE_MAX], json[DONGLE_USB_JSON_MAX];
    size_t frame_length = 0;
    uint32_t last_request_id = 0;
    TickType_t last_input = xTaskGetTickCount();
    while (s_session_active) {
        int received = uart_read_bytes(USB_UART, input, sizeof(input), pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
        if (received > 0) {
            last_input = xTaskGetTickCount();
            for (int i = 0; i < received; i++) {
                if (frame_length >= sizeof(frame)) { frame_length = 0; continue; }
                frame[frame_length++] = input[i];
                if (input[i] != 0) continue;
                size_t json_length = 0;
                dongle_usb_codec_error_t codec = dongle_usb_decode(frame, frame_length, json, sizeof(json), &json_length);
                frame_length = 0;
                if (codec != DONGLE_USB_CODEC_OK) continue;
                cJSON *root = cJSON_ParseWithLengthOpts((const char *)json, json_length, NULL, true);
                if (!root || !cJSON_IsObject(root)) { cJSON_Delete(root); continue; }
                const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session_id");
                const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
                if (!cJSON_IsString(sid) || strcmp(sid->valuestring, session_id) != 0 || !cJSON_IsString(type)) { cJSON_Delete(root); continue; }
                esp_err_t err = ESP_OK;
                if (strcmp(type->valuestring, "heartbeat") == 0) {
                    err = send_heartbeat_ack(session_id);
                } else if (strcmp(type->valuestring, "close") == 0) {
                    cJSON *close = cJSON_CreateObject();
                    if (!close) err = ESP_ERR_NO_MEM;
                    else {
                        cJSON_AddNumberToObject(close, "v", 1);
                        cJSON_AddStringToObject(close, "type", "close_ack");
                        cJSON_AddNumberToObject(close, "request_id", 0);
                        cJSON_AddStringToObject(close, "session_id", session_id);
                        cJSON_AddItemToObject(close, "payload", cJSON_CreateObject());
                        err = send_json(close);
                        cJSON_Delete(close);
                    }
                    cJSON_Delete(root);
                    return err;
                } else if (strcmp(type->valuestring, "request") == 0) {
                    err = handle_request(root, session_id, &last_request_id);
                }
                cJSON_Delete(root);
                if (err != ESP_OK) return err;
            }
        }
        char record[USB_LOG_RECORD_MAX]; size_t record_length;
        while (pop_log(record, &record_length)) {
            esp_err_t err = send_event_log(record, record_length);
            if (err != ESP_OK) return err;
        }
        if (xTaskGetTickCount() - last_input > pdMS_TO_TICKS(USB_SESSION_IDLE_TIMEOUT_MS)) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t flush_raw_logs(void)
{
    char record[USB_LOG_RECORD_MAX];
    size_t length;
    while (pop_log(record, &length)) {
        esp_err_t err = write_bytes((const uint8_t *)record, length);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static void drain_session_residual(void)
{
    uint8_t discarded[64];
    size_t total = 0;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(USB_RESIDUAL_DRAIN_MS);
    while (total < USB_RESIDUAL_DRAIN_MAX && xTaskGetTickCount() < deadline) {
        size_t room = USB_RESIDUAL_DRAIN_MAX - total;
        int received = uart_read_bytes(USB_UART, discarded, room < sizeof(discarded) ? room : sizeof(discarded),
                                       pdMS_TO_TICKS(1));
        if (received <= 0) break;
        total += (size_t)received;
    }
}

static esp_err_t run_negotiation(void)
{
    char line[USB_LINE_MAX] = {0};
    size_t line_length = 0;
    size_t residual_newlines = 2;
    TickType_t start = xTaskGetTickCount();
    while (xTaskGetTickCount() - start < pdMS_TO_TICKS(USB_NEGOTIATION_TIMEOUT_MS)) {
        uint8_t bytes[64];
        int received = uart_read_bytes(USB_UART, bytes, sizeof(bytes), pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
        for (int i = 0; i < received; i++) {
            if (line_length == 0 && residual_newlines != 0 && (bytes[i] == '\r' || bytes[i] == '\n')) {
                residual_newlines--;
                continue;
            }
            if (line_length + 1 >= sizeof(line)) { line_length = 0; continue; }
            line[line_length++] = (char)bytes[i];
            line[line_length] = '\0';
            if (bytes[i] != '\n') continue;
            char nonce[33];
            if (!parse_negotiation(line, nonce)) { line_length = 0; continue; }
            char ack[64];
            snprintf(ack, sizeof(ack), "DMUSB/1 ACK %s\r\n", nonce);
            esp_err_t err = write_text(ack);
            if (err != ESP_OK) return err;
            uint32_t high = esp_random(), low = esp_random();
            char session_id[17];
            snprintf(session_id, sizeof(session_id), "%08" PRIx32 "%08" PRIx32, high, low);
            cJSON *hello = cJSON_CreateObject();
            if (!hello) return ESP_ERR_NO_MEM;
            cJSON_AddNumberToObject(hello, "v", 1);
            cJSON_AddStringToObject(hello, "type", "hello_ack");
            cJSON_AddNumberToObject(hello, "request_id", 0);
            cJSON_AddStringToObject(hello, "session_id", session_id);
            cJSON *payload = cJSON_AddObjectToObject(hello, "payload");
            cJSON_AddNumberToObject(payload, "version", 1);
            cJSON_AddStringToObject(payload, "session_id", session_id);
            s_session_active = true;
            err = send_json(hello);
            cJSON_Delete(hello);
            if (err != ESP_OK) return err;
            return run_session(session_id);
        }
        esp_err_t err = flush_raw_logs();
        if (err != ESP_OK) return err;
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t dongle_m_usb_management_command(void)
{
    if (!uart_is_driver_installed(USB_UART)) return ESP_ERR_INVALID_STATE;
    s_output_mutex = xSemaphoreCreateMutex();
    if (s_output_mutex == NULL) return ESP_ERR_NO_MEM;
    /* The VFS driver is already installed by ESP-IDF console.  Do not replace
     * it: temporarily select literal LF output so encoded frames stay exact. */
    bool line_endings_changed = false;
    esp_err_t err = uart_vfs_dev_port_set_tx_line_endings(USB_UART, ESP_LINE_ENDINGS_LF);
    if (err == ESP_OK) {
        line_endings_changed = true;
        s_output_active = true;
        s_session_active = false;
        s_previous_vprintf = esp_log_set_vprintf(usb_vprintf);
        err = write_text("DMUSB/1 READY\r\n");
        if (err == ESP_OK) err = run_negotiation();
        s_session_active = false;
        drain_session_residual();
    }
    if (s_output_mutex != NULL) (void)xSemaphoreTake(s_output_mutex, pdMS_TO_TICKS(USB_CONTROL_WRITE_BUDGET_MS));
    vprintf_like_t previous = s_previous_vprintf;
    if (s_output_active) (void)esp_log_set_vprintf(previous);
    s_output_active = false;
    s_previous_vprintf = NULL;
    if (s_output_mutex != NULL) xSemaphoreGive(s_output_mutex);
    if (line_endings_changed) (void)uart_vfs_dev_port_set_tx_line_endings(USB_UART, ESP_LINE_ENDINGS_CRLF);
    if (s_output_mutex != NULL) { vSemaphoreDelete(s_output_mutex); s_output_mutex = NULL; }
    return err;
}

#else
esp_err_t dongle_m_usb_management_command(void) { return ESP_ERR_NOT_SUPPORTED; }
#endif
