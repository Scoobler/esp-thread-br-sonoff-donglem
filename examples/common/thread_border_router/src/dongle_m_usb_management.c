#include "dongle_m_usb_management.h"

#include <stdarg.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "driver/uart.h"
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
#include "dongle_m_embedded_rcp.h"
#include "dongle_m_settings.h"
#include "dongle_usb_codec.h"
#if CONFIG_ESP_BR_SETTINGS
#include "esp_br_settings.h"
#endif

const char *dongle_m_network_state_name(void);

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M

#define TAG "dongle_m_usb"
#define USB_UART UART_NUM_0
#define USB_NEGOTIATION_TIMEOUT_MS 2000
#define USB_SESSION_IDLE_TIMEOUT_MS 6000
#define USB_RELEASE_TIMEOUT_MS 1000
#define USB_HEARTBEAT_INTERVAL_MS 2000
#define USB_READ_TIMEOUT_MS 20
#define USB_LINE_MAX 80
#define USB_LOG_RECORD_MAX 512
#define USB_LOG_RECORDS 6
#define USB_TASK_STACK_BYTES 8192
#define USB_TASK_PRIORITY 5
#define USB_RESIDUAL_DRAIN_MS 20
#define USB_RESIDUAL_DRAIN_MAX DONGLE_USB_WIRE_MAX
#if CONFIG_ESP_BR_SETTINGS
#define USB_BACKUP_MAX_BYTES ESP_BR_SETTINGS_RESTORE_MAX_JSON_BYTES
#else
#define USB_BACKUP_MAX_BYTES 0u
#endif
#define USB_BACKUP_CHUNK_BYTES 512u
#define USB_TRANSFER_IDLE_TIMEOUT_MS 30000u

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
static bool s_restart_after_session;
static unsigned s_console_writers;
/* Only the management task accesses these bounded session buffers. */
static uint8_t s_input[128];
static uint8_t s_frame[DONGLE_USB_WIRE_MAX];
static uint8_t s_json[DONGLE_USB_DECODED_MAX + 1];
static uint8_t s_wire[DONGLE_USB_WIRE_MAX];
static char s_print[DONGLE_USB_JSON_MAX + 1];
static char s_record[USB_LOG_RECORD_MAX];
static portMUX_TYPE s_command_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_command_running;
static SemaphoreHandle_t s_done;
static esp_err_t s_result;
static const char *s_stage;
static unsigned s_tx_count, s_tx_errors;
static UBaseType_t s_stack_low_water;
static uint8_t s_console_pending[sizeof(s_input)];
static size_t s_console_pending_length;
typedef struct {
    uint8_t *bytes;
    size_t length;
    size_t offset;
    uint32_t crc;
    uint32_t next_sequence;
    TickType_t touched;
    bool restoring;
} usb_transfer_t;
static usb_transfer_t s_transfer;

static void wipe_json_strings(cJSON *item)
{
    for (; item; item = item->next) {
        if (cJSON_IsString(item) && item->valuestring) memset(item->valuestring, 0, strlen(item->valuestring));
        wipe_json_strings(item->child);
    }
}

static void secure_delete_json(cJSON *item)
{
    wipe_json_strings(item);
    cJSON_Delete(item);
}

static esp_err_t write_bytes(const uint8_t *data, size_t length)
{
    int written = uart_write_bytes(USB_UART, data, length);
    s_tx_count++;
    if (written < 0 || (size_t)written != length) {
        s_tx_errors++;
        return ESP_FAIL;
    }
    return ESP_OK;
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

/* The ESP-IDF OpenThread CLI uses vprintf from its worker, independently of
 * the console task and ESP log hook. Intercept direct vprintf references so
 * asynchronous CLI output cannot split a management frame. */
int __real_vprintf(const char *format, va_list args);
int __wrap_vprintf(const char *format, va_list args)
{
    taskENTER_CRITICAL(&s_logs.mux);
    bool active = s_output_active;
    if (!active) s_console_writers++;
    taskEXIT_CRITICAL(&s_logs.mux);
    if (active) return usb_vprintf(format, args);
    int result = __real_vprintf(format, args);
    taskENTER_CRITICAL(&s_logs.mux);
    s_console_writers--;
    taskEXIT_CRITICAL(&s_logs.mux);
    return result;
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

/* A normal CLOSE is not the UART ownership boundary.  The browser must echo
 * this fresh token before the synchronous command returns to the REPL.  That
 * establishes a fenced handoff, including when the close frame and release
 * line arrive in one UART read.  The browser waits for CONSOLE before sending
 * subsequent console input. */
static bool parse_release(const char *line, const char token[17])
{
    static const char prefix[] = "DMUSB/1 RELEASE ";
    size_t prefix_length = sizeof(prefix) - 1;
    size_t length = strlen(line);
    return length == prefix_length + 16 + 2 && strncmp(line, prefix, prefix_length) == 0 &&
           memcmp(line + prefix_length, token, 16) == 0 && line[length - 2] == '\r' && line[length - 1] == '\n';
}

static esp_err_t write_text(const char *text)
{
    return write_bytes((const uint8_t *)text, strlen(text));
}

static esp_err_t send_json(const cJSON *object)
{
    if (!cJSON_PrintPreallocated((cJSON *)object, s_print, sizeof(s_print), false)) {
        memset(s_print, 0, sizeof(s_print));
        return ESP_ERR_INVALID_SIZE;
    }
    size_t wire_length = 0;
    dongle_usb_codec_error_t codec = dongle_usb_encode((const uint8_t *)s_print, strlen(s_print), s_wire, sizeof(s_wire), &wire_length);
    if (codec != DONGLE_USB_CODEC_OK) {
        memset(s_print, 0, sizeof(s_print)); memset(s_wire, 0, sizeof(s_wire));
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t error = write_bytes(s_wire, wire_length);
    memset(s_print, 0, sizeof(s_print));
    memset(s_wire, 0, sizeof(s_wire));
    return error;
}

/* Envelope builders take ownership of result/error even on failure. */
static cJSON *make_envelope(const char *type, uint32_t id, const char *session_id, cJSON **payload)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    if (!cJSON_AddNumberToObject(root, "v", 1) || !cJSON_AddStringToObject(root, "type", type) ||
        !cJSON_AddNumberToObject(root, "request_id", id) ||
        (session_id && !cJSON_AddStringToObject(root, "session_id", session_id)) ||
        !(*payload = cJSON_AddObjectToObject(root, "payload"))) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static esp_err_t send_response(uint32_t request_id, const char *session_id, cJSON *result, cJSON *error)
{
    cJSON *payload = NULL;
    cJSON *root = make_envelope("response", request_id, session_id, &payload);
    if (!result && !error) result = cJSON_CreateObject();
    bool error_added = false;
    bool result_added = false;
    bool ok = root && payload;
    if (ok && error) { error_added = cJSON_AddItemToObject(payload, "error", error); ok = error_added; }
    if (ok && result) { result_added = cJSON_AddItemToObject(payload, "result", result); ok = result_added; }
    if (ok) ok = cJSON_AddBoolToObject(payload, "ok", error == NULL) != NULL;
    if (!ok) {
        if (error && !error_added) secure_delete_json(error);
        if (result && !result_added) secure_delete_json(result);
        secure_delete_json(root);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = send_json(root);
    secure_delete_json(root);
    return err;
}

static esp_err_t send_error(uint32_t request_id, const char *session_id, const char *code, bool retryable)
{
    cJSON *error = cJSON_CreateObject();
    if (!error) return ESP_ERR_NO_MEM;
    if (!cJSON_AddStringToObject(error, "code", code) || !cJSON_AddStringToObject(error, "message", code) ||
        !cJSON_AddBoolToObject(error, "retryable", retryable)) {
        cJSON_Delete(error);
        return ESP_ERR_NO_MEM;
    }
    return send_response(request_id, session_id, NULL, error);
}

static esp_err_t send_simple(const char *type, const char *session_id)
{
    cJSON *payload = NULL;
    cJSON *root = make_envelope(type, 0, session_id, &payload);
    if (!root) return ESP_ERR_NO_MEM;
    esp_err_t err = send_json(root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t send_event_log(const char *record, size_t length)
{
    cJSON *payload = NULL;
    cJSON *root = make_envelope("log", 0, NULL, &payload);
    if (!root) return ESP_ERR_NO_MEM;
    char text[USB_LOG_RECORD_MAX];
    size_t copy_length = length < sizeof(text) - 1 ? length : sizeof(text) - 1;
    memcpy(text, record, copy_length);
    text[copy_length] = '\0';
    if (!cJSON_AddStringToObject(payload, "text", text)) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = send_json(root);
    cJSON_Delete(root);
    return err;
}

static bool add_info(cJSON *result)
{
    const esp_app_desc_t *app = esp_app_get_description();
    if (!cJSON_AddStringToObject(result, "product", "sonoff-dongle-m")) return false;
    if (!cJSON_AddStringToObject(result, "chip", "ESP32")) return false;
    if (!cJSON_AddStringToObject(result, "firmware_version", app ? app->version : "unknown")) return false;
    if (!cJSON_AddStringToObject(result, "idf_version", esp_get_idf_version())) return false;
    if (!cJSON_AddNumberToObject(result, "free_heap", esp_get_free_heap_size())) return false;
    return true;
}


static bool add_capabilities(cJSON *result)
{
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    const bool rcp_update_available = false;
#else
    const bool rcp_update_available = true;
#endif
    if (!cJSON_AddBoolToObject(result, "device_info", true)) return false;
    if (!cJSON_AddBoolToObject(result, "capabilities", true)) return false;
    if (!cJSON_AddBoolToObject(result, "rcp_status", true)) return false;
    if (!cJSON_AddBoolToObject(result, "settings_read", true)) return false;
    if (!cJSON_AddBoolToObject(result, "settings_write", CONFIG_ESP_BR_SETTINGS != 0)) return false;
    if (!cJSON_AddBoolToObject(result, "backup", CONFIG_ESP_BR_SETTINGS != 0)) return false;
    if (!cJSON_AddBoolToObject(result, "restore", CONFIG_ESP_BR_SETTINGS != 0)) return false;
    if (!cJSON_AddNumberToObject(result, "transfer_max_bytes", USB_BACKUP_MAX_BYTES)) return false;
    if (!cJSON_AddNumberToObject(result, "transfer_chunk_bytes", USB_BACKUP_CHUNK_BYTES)) return false;
    if (!cJSON_AddBoolToObject(result, "rcp_update", rcp_update_available)) return false;
    if (!cJSON_AddBoolToObject(result, "firmware_flash", false)) return false;
    return true;
}

static void clear_transfer(void)
{
    if (s_transfer.bytes) {
        memset(s_transfer.bytes, 0, s_transfer.length + 1);
        free(s_transfer.bytes);
    }
    memset(&s_transfer, 0, sizeof(s_transfer));
}

static bool transfer_expired(void)
{
    if (!s_transfer.bytes) return false;
    if (xTaskGetTickCount() - s_transfer.touched <= pdMS_TO_TICKS(USB_TRANSFER_IDLE_TIMEOUT_MS)) return false;
    clear_transfer();
    return true;
}

static bool get_u32(const cJSON *object, const char *key, uint32_t *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > UINT32_MAX ||
        item->valuedouble != (double)(uint32_t)item->valuedouble) return false;
    *value = (uint32_t)item->valuedouble;
    return true;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex_bytes(const cJSON *item, uint8_t *bytes, size_t capacity, size_t *length)
{
    if (!cJSON_IsString(item)) return false;
    size_t hex_length = strlen(item->valuestring);
    if (hex_length == 0 || (hex_length & 1) || hex_length / 2 > capacity) return false;
    for (size_t i = 0; i < hex_length / 2; i++) {
        int hi = hex_digit(item->valuestring[i * 2]);
        int lo = hex_digit(item->valuestring[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        bytes[i] = (uint8_t)((hi << 4) | lo);
    }
    *length = hex_length / 2;
    return true;
}

static bool add_hex_bytes(cJSON *result, const uint8_t *bytes, size_t length)
{
    static const char digits[] = "0123456789abcdef";
    char *text = malloc(length * 2 + 1);
    if (!text) return false;
    for (size_t i = 0; i < length; i++) { text[i * 2] = digits[bytes[i] >> 4]; text[i * 2 + 1] = digits[bytes[i] & 15]; }
    text[length * 2] = '\0';
    bool ok = cJSON_AddStringToObject(result, "data_hex", text) != NULL;
    memset(text, 0, length * 2);
    free(text);
    return ok;
}


static bool request_id_valid(const cJSON *item, uint32_t previous, uint32_t *id)
{
    if (!cJSON_IsNumber(item) || item->valuedouble < 1 || item->valuedouble > UINT32_MAX ||
        item->valuedouble != (double)(uint32_t)item->valuedouble) return false;
    *id = (uint32_t)item->valuedouble;
    return *id > previous;
}

static esp_err_t handle_request_impl(const cJSON *root, const char *session_id, uint32_t *last_request_id)
{
    const cJSON *request_id = cJSON_GetObjectItemCaseSensitive(root, "request_id");
    uint32_t id;
    if (!request_id_valid(request_id, *last_request_id, &id)) return send_error(0, session_id, "DUPLICATE_REQUEST_ID", false);
    *last_request_id = id;
    const cJSON *operation = cJSON_GetObjectItemCaseSensitive(root, "operation");
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
    if (!cJSON_IsString(operation)) return send_error(id, session_id, "INVALID_ARGUMENT", false);
    if (dongle_m_settings_rcp_update_active() &&
        (strcmp(operation->valuestring, "device.restart_after_close") == 0 ||
         strcmp(operation->valuestring, "rcp.request_update") == 0 ||
         strcmp(operation->valuestring, "settings.set") == 0 ||
         strcmp(operation->valuestring, "wifi.set") == 0 ||
         strcmp(operation->valuestring, "dataset.set") == 0 ||
         strcmp(operation->valuestring, "restore.commit") == 0)) {
        return send_error(id, session_id, "RCP_UPDATE_ACTIVE", false);
    }
    if (transfer_expired()) return send_error(id, session_id, "TRANSFER_EXPIRED", false);
    cJSON *result = cJSON_CreateObject();
    if (!result) return ESP_ERR_NO_MEM;
    bool ok = false;
    if (strcmp(operation->valuestring, "device.get_info") == 0) ok = add_info(result);
    else if (strcmp(operation->valuestring, "capabilities.get") == 0) ok = add_capabilities(result);
    else if (strcmp(operation->valuestring, "rcp.get_status") == 0) ok = dongle_m_settings_add_rcp_status(result);
    else if (strcmp(operation->valuestring, "backup.get_availability") == 0) {
        ok = esp_br_settings_management_backup_availability(result) == ESP_OK;
    } else if (strcmp(operation->valuestring, "restore.get_readiness") == 0) {
        cJSON *rcp_status = cJSON_CreateObject();
        bool rcp_known = rcp_status && dongle_m_settings_add_rcp_status(rcp_status) &&
                         cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(rcp_status, "available"));
        cJSON_Delete(rcp_status);
        ok = esp_br_settings_management_restore_readiness(result) == ESP_OK &&
             cJSON_AddStringToObject(result, "network_state", dongle_m_network_state_name()) &&
             cJSON_AddStringToObject(result, "rcp_state", dongle_m_settings_in_rcp_fault_hold() ? "fault_hold" :
                                      rcp_known ? "healthy" : "unknown");
    } else if (strcmp(operation->valuestring, "device.restart_after_close") == 0) {
        ok = cJSON_AddBoolToObject(result, "restart_after_close", true) != NULL;
        if (ok) s_restart_after_session = true;
    }
    else if (strcmp(operation->valuestring, "settings.get") == 0) ok = dongle_m_settings_add_usb_readonly(result);
    else if (strcmp(operation->valuestring, "rcp.request_update") == 0) {
        ok = dongle_m_settings_request_rcp_update() == ESP_OK;
        const dongle_m_embedded_rcp_t *bundle = dongle_m_embedded_rcp_get();
        if (ok && bundle && bundle->sha256) ok = cJSON_AddStringToObject(result, "transaction_id", bundle->sha256) != NULL;
        if (ok) ok = cJSON_AddBoolToObject(result, "restart_after_close", true) != NULL;
        if (ok) s_restart_after_session = true;
    }
#if CONFIG_ESP_BR_SETTINGS
    else if (strcmp(operation->valuestring, "settings.set") == 0) {
        const cJSON *changes = cJSON_GetObjectItemCaseSensitive(payload, "changes");
        cJSON *errors = cJSON_CreateObject();
        ok = errors && esp_br_settings_management_set(changes, result, errors) == ESP_OK;
        if (!ok && errors) cJSON_AddItemToObject(result, "errors", errors); else cJSON_Delete(errors);
    } else if (strcmp(operation->valuestring, "wifi.get") == 0) {
        ok = esp_br_settings_management_wifi_get(result) == ESP_OK;
    } else if (strcmp(operation->valuestring, "wifi.set") == 0) {
        ok = esp_br_settings_management_wifi_set(payload, result) == ESP_OK;
        if (!ok) cJSON_AddStringToObject(result, "status", "failed; configuration unchanged or rollback attempted");
    } else if (strcmp(operation->valuestring, "dataset.get") == 0) {
        esp_err_t dataset_error = esp_br_settings_management_dataset_get(result);
        if (dataset_error == ESP_ERR_INVALID_STATE) {
            cJSON_Delete(result); return send_error(id, session_id, "THREAD_UNAVAILABLE", false);
        }
        if (dataset_error == ESP_ERR_NOT_FOUND) {
            cJSON_Delete(result); return send_error(id, session_id, "DATASET_UNAVAILABLE", false);
        }
        ok = dataset_error == ESP_OK;
    } else if (strcmp(operation->valuestring, "dataset.set") == 0) {
        esp_err_t dataset_error = esp_br_settings_management_dataset_set(payload, result);
        if (dataset_error == ESP_ERR_INVALID_STATE) {
            cJSON_Delete(result); return send_error(id, session_id, "THREAD_UNAVAILABLE", false);
        }
        ok = dataset_error == ESP_OK;
    } else if (strcmp(operation->valuestring, "backup.begin") == 0) {
        if (s_transfer.bytes) { cJSON_Delete(result); return send_error(id, session_id, "TRANSFER_BUSY", true); }
        const cJSON *sections = cJSON_GetObjectItemCaseSensitive(payload, "sections");
        bool device = !sections || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sections, "device"));
        bool settings = !sections || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sections, "advanced_thread"));
        bool wifi = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sections, "wifi"));
        bool dataset = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sections, "active_thread_dataset"));
        cJSON *backup = NULL;
        esp_err_t error = esp_br_settings_management_backup(device, settings, wifi, dataset, &backup);
        const cJSON *backup_sections = backup ? cJSON_GetObjectItemCaseSensitive(backup, "sections") : NULL;
        const char *names[] = {"device", "advanced_thread", "wifi", "active_thread_dataset"};
        bool selected[] = {device, settings, wifi, dataset};
        bool unavailable = false;
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            const cJSON *section = cJSON_GetObjectItemCaseSensitive(backup_sections, names[i]);
            const cJSON *available = cJSON_GetObjectItemCaseSensitive(section, "available");
            if (selected[i] && cJSON_IsFalse(available)) unavailable = true;
        }
        if (unavailable) {
            secure_delete_json(backup); cJSON_Delete(result);
            return send_error(id, session_id, "SECTION_UNAVAILABLE", false);
        }
        char *json = error == ESP_OK ? cJSON_PrintUnformatted(backup) : NULL;
        size_t length = json ? strlen(json) : 0;
        if (!json || length == 0 || length > USB_BACKUP_MAX_BYTES) {
            if (json) cJSON_free(json);
            secure_delete_json(backup); cJSON_Delete(result);
            return send_error(id, session_id, error == ESP_OK ? "TRANSFER_TOO_LARGE" : "SECTION_UNAVAILABLE", false);
        }
        s_transfer.bytes = malloc(length + 1);
        if (!s_transfer.bytes) {
            cJSON_free(json); secure_delete_json(backup); cJSON_Delete(result);
            return send_error(id, session_id, "RESOURCE_UNAVAILABLE", true);
        }
        memcpy(s_transfer.bytes, json, length);
        s_transfer.length = length; s_transfer.crc = dongle_usb_crc32(s_transfer.bytes, length);
        s_transfer.touched = xTaskGetTickCount();
        memset(json, 0, length);
        cJSON_free(json); secure_delete_json(backup);
        ok = cJSON_AddNumberToObject(result, "total_bytes", length) &&
             cJSON_AddNumberToObject(result, "chunk_bytes", USB_BACKUP_CHUNK_BYTES) &&
             cJSON_AddNumberToObject(result, "crc32", s_transfer.crc);
    } else if (strcmp(operation->valuestring, "backup.read") == 0) {
        uint32_t offset, sequence, length;
        if (!s_transfer.bytes || s_transfer.restoring || !get_u32(payload, "offset", &offset) ||
            !get_u32(payload, "sequence", &sequence) || !get_u32(payload, "length", &length) ||
            offset != s_transfer.offset || sequence != s_transfer.next_sequence || length == 0 ||
            length > USB_BACKUP_CHUNK_BYTES || length > s_transfer.length - s_transfer.offset) {
            clear_transfer(); cJSON_Delete(result); return send_error(id, session_id, "INVALID_TRANSFER_RANGE", false);
        }
        ok = add_hex_bytes(result, s_transfer.bytes + offset, length);
        cJSON_AddNumberToObject(result, "offset", offset);
        cJSON_AddNumberToObject(result, "sequence", sequence);
        cJSON_AddNumberToObject(result, "length", length);
        cJSON_AddNumberToObject(result, "crc32", dongle_usb_crc32(s_transfer.bytes + offset, length));
        s_transfer.offset += length; s_transfer.next_sequence++; s_transfer.touched = xTaskGetTickCount();
        if (s_transfer.offset == s_transfer.length) cJSON_AddBoolToObject(result, "complete", true);
    } else if (strcmp(operation->valuestring, "backup.abort") == 0) {
        clear_transfer(); ok = cJSON_AddBoolToObject(result, "aborted", true);
    } else if (strcmp(operation->valuestring, "restore.begin") == 0) {
        uint32_t length, crc;
        if (s_transfer.bytes || !get_u32(payload, "total_bytes", &length) || !get_u32(payload, "crc32", &crc) ||
            length == 0 || length > USB_BACKUP_MAX_BYTES) {
            cJSON_Delete(result); return send_error(id, session_id, "INVALID_TRANSFER_SIZE", false);
        }
        s_transfer.bytes = malloc((size_t)length + 1);
        if (!s_transfer.bytes) { cJSON_Delete(result); return send_error(id, session_id, "RESOURCE_UNAVAILABLE", true); }
        s_transfer.length = length; s_transfer.crc = crc; s_transfer.restoring = true;
        s_transfer.touched = xTaskGetTickCount();
        ok = cJSON_AddNumberToObject(result, "chunk_bytes", USB_BACKUP_CHUNK_BYTES) &&
             cJSON_AddBoolToObject(result, "ready", true);
    } else if (strcmp(operation->valuestring, "restore.chunk") == 0) {
        uint32_t offset, sequence, crc; size_t length = 0;
        uint8_t chunk[USB_BACKUP_CHUNK_BYTES];
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(payload, "data_hex");
        if (!s_transfer.bytes || !s_transfer.restoring || !get_u32(payload, "offset", &offset) ||
            !get_u32(payload, "sequence", &sequence) || !get_u32(payload, "crc32", &crc) ||
            offset != s_transfer.offset || sequence != s_transfer.next_sequence ||
            !read_hex_bytes(data, chunk, sizeof(chunk), &length) || length > s_transfer.length - s_transfer.offset ||
            dongle_usb_crc32(chunk, length) != crc) {
            memset(chunk, 0, sizeof(chunk)); clear_transfer(); cJSON_Delete(result);
            return send_error(id, session_id, "INVALID_TRANSFER_CHUNK", false);
        }
        memcpy(s_transfer.bytes + offset, chunk, length); memset(chunk, 0, sizeof(chunk));
        s_transfer.offset += length; s_transfer.next_sequence++; s_transfer.touched = xTaskGetTickCount();
        s_transfer.bytes[s_transfer.offset] = '\0';
        ok = cJSON_AddNumberToObject(result, "received_bytes", s_transfer.offset) != NULL;
        if (s_transfer.offset == s_transfer.length) cJSON_AddBoolToObject(result, "complete", true);
    } else if (strcmp(operation->valuestring, "restore.abort") == 0) {
        clear_transfer(); ok = cJSON_AddBoolToObject(result, "aborted", true);
    } else if (strcmp(operation->valuestring, "restore.commit") == 0) {
        if (!s_transfer.bytes || !s_transfer.restoring || s_transfer.offset != s_transfer.length ||
            dongle_usb_crc32(s_transfer.bytes, s_transfer.length) != s_transfer.crc) {
            clear_transfer(); cJSON_Delete(result); return send_error(id, session_id, "TRANSFER_INCOMPLETE_OR_CORRUPT", false);
        }
        /* Commit is the sole mutation boundary and is never replayed by this transport. */
        cJSON *service_response = NULL;
        esp_err_t restore_error = esp_br_settings_management_restore_json((const char *)s_transfer.bytes,
                                                                          s_transfer.length, &service_response);
        clear_transfer();
        if (restore_error != ESP_OK || !service_response) {
            cJSON_Delete(service_response); cJSON_Delete(result);
            return send_error(id, session_id, "RESTORE_FAILED", false);
        }
        const cJSON *service_error = cJSON_GetObjectItemCaseSensitive(service_response, "error");
        ok = cJSON_IsNumber(service_error) && service_error->valuedouble == 0;
        cJSON_AddItemToObject(result, "restore", service_response);
        if (!ok) {
            const cJSON *service_result = cJSON_GetObjectItemCaseSensitive(service_response, "result");
            const cJSON *service_errors = cJSON_GetObjectItemCaseSensitive(service_result, "errors");
            const char *dataset_error = cJSON_GetStringValue(
                cJSON_GetObjectItemCaseSensitive(service_errors, "dataset"));
            if (dataset_error && strcmp(dataset_error, "THREAD_UNAVAILABLE") == 0) {
                cJSON *error = cJSON_CreateObject();
                if (!error || !cJSON_AddStringToObject(error, "code", "THREAD_UNAVAILABLE") ||
                    !cJSON_AddStringToObject(error, "message", "OpenThread is unavailable; restore was not applied") ||
                    !cJSON_AddBoolToObject(error, "retryable", false)) {
                    cJSON_Delete(error); cJSON_Delete(result); return ESP_ERR_NO_MEM;
                }
                return send_response(id, session_id, result, error);
            }
        }
    }
#endif
    else { cJSON_Delete(result); return send_error(id, session_id, "UNSUPPORTED_OPERATION", false); }
    if (!ok) {
        cJSON *error = cJSON_CreateObject();
        if (!error || !cJSON_AddStringToObject(error, "code", "OPERATION_FAILED") ||
            !cJSON_AddStringToObject(error, "message", "operation failed or is unavailable") ||
            !cJSON_AddBoolToObject(error, "retryable", false)) {
            cJSON_Delete(error); cJSON_Delete(result); return ESP_ERR_NO_MEM;
        }
        return send_response(id, session_id, result, error);
    }
    bool completed_backup_read = strcmp(operation->valuestring, "backup.read") == 0 &&
                                 s_transfer.bytes && s_transfer.offset == s_transfer.length;
    esp_err_t response_error = send_response(id, session_id, result, NULL);
    if (completed_backup_read) clear_transfer();
    return response_error;
}

static bool request_mutates_state(const cJSON *root)
{
    const cJSON *operation = cJSON_GetObjectItemCaseSensitive(root, "operation");
    if (!cJSON_IsString(operation)) return false;
    static const char *const mutations[] = {
        "device.restart_after_close", "rcp.request_update", "settings.set", "wifi.set",
        "dataset.set", "restore.commit"
    };
    for (size_t i = 0; i < sizeof(mutations) / sizeof(mutations[0]); ++i)
        if (strcmp(operation->valuestring, mutations[i]) == 0) return true;
    return false;
}

static esp_err_t handle_request(const cJSON *root, const char *session_id, uint32_t *last_request_id)
{
    if (!request_mutates_state(root)) return handle_request_impl(root, session_id, last_request_id);
    if (!dongle_m_rcp_manager_mutation_begin()) return send_error(0, session_id, "RCP_UPDATE_ACTIVE", false);
    esp_err_t result = handle_request_impl(root, session_id, last_request_id);
    dongle_m_rcp_manager_mutation_end();
    return result;
}

static esp_err_t run_release(const uint8_t *pending, size_t pending_length)
{
    char token[17];
    snprintf(token, sizeof(token), "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
    char idle[48];
    snprintf(idle, sizeof(idle), "DMUSB/1 IDLE %s\r\n", token);
    esp_err_t err = write_text(idle);
    if (err != ESP_OK) return err;

    char line[USB_LINE_MAX] = {0};
    size_t length = 0;
    TickType_t start = xTaskGetTickCount();
    while (xTaskGetTickCount() - start < pdMS_TO_TICKS(USB_RELEASE_TIMEOUT_MS)) {
        uint8_t byte;
        int received;
        if (pending_length != 0) {
            byte = *pending++;
            pending_length--;
            received = 1;
        } else {
            received = uart_read_bytes(USB_UART, &byte, 1, pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
        }
        if (received < 0) return ESP_FAIL;
        if (received == 0) continue;
        if (length + 1 >= sizeof(line)) {
            length = 0;
            continue;
        }
        line[length++] = (char)byte;
        line[length] = '\0';
        if (byte != '\n') continue;
        if (!parse_release(line, token)) {
            length = 0;
            continue;
        }
        esp_err_t err = write_text("DMUSB/1 CONSOLE\r\n");
        if (err == ESP_OK && pending_length != 0) {
            if (pending_length > sizeof(s_console_pending)) pending_length = sizeof(s_console_pending);
            memcpy(s_console_pending, pending, pending_length);
            s_console_pending_length = pending_length;
        }
        return err;
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t run_session(const char *session_id)
{
    size_t frame_length = 0;
    uint32_t last_request_id = 0;
    TickType_t last_input = xTaskGetTickCount();
    while (s_session_active) {
        int received = uart_read_bytes(USB_UART, s_input, sizeof(s_input), pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
        if (received < 0) return ESP_FAIL;
        if (received > 0) {
            last_input = xTaskGetTickCount();
            for (int i = 0; i < received; i++) {
                if (frame_length >= sizeof(s_frame)) { frame_length = 0; continue; }
                s_frame[frame_length++] = s_input[i];
                if (s_input[i] != 0) continue;
                size_t json_length = 0;
                dongle_usb_codec_error_t codec = dongle_usb_decode(s_frame, frame_length, s_json, DONGLE_USB_JSON_MAX, &json_length);
                memset(s_frame, 0, sizeof(s_frame));
                frame_length = 0;
                if (codec != DONGLE_USB_CODEC_OK) { memset(s_json, 0, sizeof(s_json)); continue; }
                s_json[json_length] = 0;
                cJSON *root = cJSON_ParseWithLengthOpts((const char *)s_json, json_length + 1, NULL, true);
                if (!root || !cJSON_IsObject(root)) { secure_delete_json(root); continue; }
                const cJSON *sid = cJSON_GetObjectItemCaseSensitive(root, "session_id");
                const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
                if (!cJSON_IsString(sid) || strcmp(sid->valuestring, session_id) != 0 || !cJSON_IsString(type)) { secure_delete_json(root); continue; }
                esp_err_t err = ESP_OK;
                if (strcmp(type->valuestring, "heartbeat") == 0) {
                    err = send_simple("heartbeat_ack", session_id);
                } else if (strcmp(type->valuestring, "close") == 0) {
                    err = send_simple("close_ack", session_id);
                    secure_delete_json(root);
                    memset(s_json, 0, sizeof(s_json));
                    if (err != ESP_OK) return err;
                    return run_release(s_input + i + 1, (size_t)(received - i - 1));
                } else if (strcmp(type->valuestring, "request") == 0) {
                    err = handle_request(root, session_id, &last_request_id);
                }
                secure_delete_json(root);
                memset(s_json, 0, sizeof(s_json));
                if (err != ESP_OK) return err;
            }
        }
        size_t record_length;
        while (pop_log(s_record, &record_length)) {
            esp_err_t err = send_event_log(s_record, record_length);
            if (err != ESP_OK) return err;
        }
        if (xTaskGetTickCount() - last_input > pdMS_TO_TICKS(USB_SESSION_IDLE_TIMEOUT_MS)) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t flush_raw_logs(void)
{
    size_t length;
    while (pop_log(s_record, &length)) {
        esp_err_t err = write_bytes((const uint8_t *)s_record, length);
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
        uint8_t bytes[1];
        int received = uart_read_bytes(USB_UART, bytes, sizeof(bytes), pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
        if (received < 0) return ESP_FAIL;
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
            s_stage = "hello";
            size_t frame_length = 0;
            TickType_t hello_start = xTaskGetTickCount();
            while (xTaskGetTickCount() - hello_start < pdMS_TO_TICKS(USB_NEGOTIATION_TIMEOUT_MS)) {
                uint8_t byte;
                int n = uart_read_bytes(USB_UART, &byte, 1, pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
                if (n < 0) return ESP_FAIL;
                if (n == 0) continue;
                if (frame_length >= sizeof(s_frame)) return ESP_ERR_INVALID_SIZE;
                s_frame[frame_length++] = byte;
                if (byte != 0) continue;
                size_t json_length = 0;
                if (dongle_usb_decode(s_frame, frame_length, s_json, DONGLE_USB_JSON_MAX, &json_length) != DONGLE_USB_CODEC_OK)
                    return ESP_ERR_INVALID_ARG;
                memset(s_frame, 0, sizeof(s_frame));
                s_json[json_length] = 0;
                cJSON *request = cJSON_ParseWithLengthOpts((const char *)s_json, json_length + 1, NULL, true);
                const cJSON *type = cJSON_GetObjectItemCaseSensitive(request, "type");
                const cJSON *version = cJSON_GetObjectItemCaseSensitive(request, "v");
                const cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "request_id");
                const cJSON *payload = cJSON_GetObjectItemCaseSensitive(request, "payload");
                const cJSON *min = cJSON_GetObjectItemCaseSensitive(payload, "min_version");
                const cJSON *max = cJSON_GetObjectItemCaseSensitive(payload, "max_version");
                bool valid = cJSON_IsObject(request) && cJSON_IsString(type) && strcmp(type->valuestring, "hello") == 0 &&
                    cJSON_IsNumber(version) && version->valuedouble == 1 && cJSON_IsNumber(id) && id->valuedouble == 0 &&
                    cJSON_IsNumber(min) && min->valuedouble <= 1 && cJSON_IsNumber(max) && max->valuedouble >= 1;
                secure_delete_json(request);
                memset(s_json, 0, sizeof(s_json));
                if (!valid) return ESP_ERR_INVALID_ARG;
                uint32_t high = esp_random(), low = esp_random();
                char session_id[17];
                snprintf(session_id, sizeof(session_id), "%08" PRIx32 "%08" PRIx32, high, low);
                cJSON *reply_payload = NULL;
                cJSON *hello = make_envelope("hello_ack", 0, session_id, &reply_payload);
                if (!hello) return ESP_ERR_NO_MEM;
                if (!cJSON_AddNumberToObject(reply_payload, "version", 1) ||
                    !cJSON_AddStringToObject(reply_payload, "session_id", session_id)) {
                    cJSON_Delete(hello);
                    return ESP_ERR_NO_MEM;
                }
                s_stage = "hello_ack";
                err = send_json(hello);
                cJSON_Delete(hello);
                if (err != ESP_OK) return err;
                s_session_active = true;
                s_stage = "session";
                clear_transfer();
                esp_err_t session_error = run_session(session_id);
                clear_transfer();
                return session_error;
            }
            return ESP_ERR_TIMEOUT;
        }
        esp_err_t err = flush_raw_logs();
        if (err != ESP_OK) return err;
    }
    return ESP_ERR_TIMEOUT;
}

static void management_task(void *arg)
{
    (void)arg;
    s_stage = "ready";
    s_tx_count = s_tx_errors = 0;
    taskENTER_CRITICAL(&s_logs.mux);
    s_output_active = true;
    taskEXIT_CRITICAL(&s_logs.mux);
    s_session_active = false;
    s_previous_vprintf = esp_log_set_vprintf(usb_vprintf);
    /* Drain writers admitted before the ownership transition. */
    for (;;) {
        taskENTER_CRITICAL(&s_logs.mux);
        bool drained = s_console_writers == 0;
        taskEXIT_CRITICAL(&s_logs.mux);
        if (drained) break;
        vTaskDelay(1);
    }
    esp_err_t err = uart_wait_tx_done(USB_UART, portMAX_DELAY);
    if (err == ESP_OK) err = write_text("DMUSB/1 READY\r\n");
    if (err == ESP_OK) {
        s_stage = "negotiate";
        err = run_negotiation();
    }
    s_session_active = false;
    /* A successful CLOSE consumed the explicit release fence.  Do not race the
     * resumed REPL by draining bytes the browser may send after CONSOLE. */
    if (err != ESP_OK) drain_session_residual();
    esp_err_t tx_done = uart_wait_tx_done(USB_UART, portMAX_DELAY);
    if (err == ESP_OK && tx_done != ESP_OK) err = tx_done;
    (void)esp_log_set_vprintf(s_previous_vprintf);
    s_previous_vprintf = NULL;
    taskENTER_CRITICAL(&s_logs.mux);
    s_output_active = false;
    s_logs.head = s_logs.count = 0;
    taskEXIT_CRITICAL(&s_logs.mux);
    s_stack_low_water = uxTaskGetStackHighWaterMark(NULL);
    s_result = err;
    if (s_restart_after_session && err == ESP_OK) {
        s_restart_after_session = false;
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }
    s_restart_after_session = false;
    xSemaphoreGive(s_done);
    vTaskDelete(NULL);
}

esp_err_t dongle_m_usb_management_command(void)
{
    if (!uart_is_driver_installed(USB_UART)) return ESP_ERR_INVALID_STATE;
    taskENTER_CRITICAL(&s_command_mux);
    bool busy = s_command_running;
    if (!busy) s_command_running = true;
    taskEXIT_CRITICAL(&s_command_mux);
    if (busy) return ESP_ERR_INVALID_STATE;
    s_console_pending_length = 0;
    s_done = xSemaphoreCreateBinary();
    if (s_done == NULL) {
        taskENTER_CRITICAL(&s_command_mux);
        s_command_running = false;
        taskEXIT_CRITICAL(&s_command_mux);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(management_task, "usb_mgmt", USB_TASK_STACK_BYTES, NULL, USB_TASK_PRIORITY, NULL) != pdPASS) {
        vSemaphoreDelete(s_done);
        taskENTER_CRITICAL(&s_command_mux);
        s_command_running = false;
        taskEXIT_CRITICAL(&s_command_mux);
        return ESP_ERR_NO_MEM;
    }
    while (xSemaphoreTake(s_done, portMAX_DELAY) != pdTRUE) {
        /* Do not release the console before the worker completes cleanup. */
    }
    vSemaphoreDelete(s_done);
    esp_err_t result = s_result;
    ESP_LOGI(TAG, "stage=%s result=%s tx=%u tx_errors=%u stack_free=%u bytes",
             s_stage, esp_err_to_name(result), s_tx_count, s_tx_errors, (unsigned)s_stack_low_water);
    taskENTER_CRITICAL(&s_command_mux);
    s_command_running = false;
    taskEXIT_CRITICAL(&s_command_mux);
    return result;
}

size_t dongle_m_usb_management_take_console_input(uint8_t *destination, size_t capacity)
{
    if (destination == NULL || capacity == 0) return 0;
    size_t length = s_console_pending_length < capacity ? s_console_pending_length : capacity;
    if (length != 0) {
        memcpy(destination, s_console_pending, length);
        memmove(s_console_pending, s_console_pending + length, s_console_pending_length - length);
        s_console_pending_length -= length;
    }
    return length;
}

#else
esp_err_t dongle_m_usb_management_command(void) { return ESP_ERR_NOT_SUPPORTED; }
size_t dongle_m_usb_management_take_console_input(uint8_t *destination, size_t capacity)
{ (void)destination; (void)capacity; return 0; }
#endif
