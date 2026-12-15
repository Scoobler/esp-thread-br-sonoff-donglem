/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_network.h"
#include "dongle_eth_link.h"
#include "dongle_m_led.h"
#include "dongle_m_settings.h"

#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE

#include <stdint.h>
#include <string.h>

#include "esp_br_web.h"
#include "esp_br_wifi_config.h"
#include "esp_check.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_openthread_types.h"
#include "esp_ot_wifi_cmd.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "example_common_private.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs.h"
#include "protocol_examples_common.h"

#define TAG "dongle_m_network"
#define NVS_NAMESPACE "br"
#define NVS_FAIL_COUNT "fail_count"
#define NVS_LAST_SSID "last_ssid"
#define NVS_SLOW_DHCP "slow_dhcp"
#define NVS_ETH_RECOVERIES "eth_recover"
#define SSID_MAX_LEN 32
#define PASSWORD_MAX_LEN 64
#define ETH_READY BIT0
#define WIFI_READY BIT1
#define ETH_LINK BIT2
#define PROVISION_POLL_MS 1000
#define ETH_RECOVERY_COOLDOWN_MS (30 * 60 * 1000)
#define ETH_RECOVERY_RESET_MS (10 * 60 * 1000)
#define ETHERNET_ONLY_REMINDER_MS (60 * 1000)

static EventGroupHandle_t s_events;
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
static TaskHandle_t s_eth_task;
static bool s_dhcp_timed_out;
#endif
static TaskHandle_t s_runtime_task;

#if CONFIG_ESP_BR_DONGLE_M_WEB_GATE
static portMUX_TYPE s_web_gate_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_web_gate_ot_ready;
static bool s_web_gate_has_backbone;
static bool s_web_gate_started;
static ip_event_got_ip_t s_web_gate_got_ip;
static int32_t s_web_gate_ip_event;
#endif

typedef enum {
    DONGLE_M_INFRA_NONE,
    DONGLE_M_INFRA_ETHERNET,
    DONGLE_M_INFRA_WIFI,
    DONGLE_M_INFRA_PROVISIONING,
} dongle_m_infra_t;

typedef enum {
    PROVISION_FAILED,
    PROVISION_WIFI,
    PROVISION_ETHERNET,
} provision_result_t;

typedef struct {
    dongle_m_infra_t selected;
    bool eth_link;
    bool eth_ip;
    bool failure_confirming;
    bool failure_action_handled;
    bool recovery_confirming;
    bool reboot_pending;
    TickType_t failure_started;
    TickType_t recovery_started;
} dongle_m_network_state_t;

static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static dongle_m_network_state_t s_state;

static dongle_m_network_state_t state_snapshot(void)
{
    dongle_m_network_state_t state;
    portENTER_CRITICAL(&s_state_lock);
    state = s_state;
    portEXIT_CRITICAL(&s_state_lock);
    return state;
}

const char *dongle_m_network_state_name(void)
{
    switch (state_snapshot().selected) {
    case DONGLE_M_INFRA_ETHERNET: return "ethernet";
    case DONGLE_M_INFRA_WIFI: return "wifi";
    case DONGLE_M_INFRA_PROVISIONING: return "provisioning";
    default: return "none";
    }
}

static void state_set_selected(dongle_m_infra_t selected)
{
    portENTER_CRITICAL(&s_state_lock);
    s_state.selected = selected;
    portEXIT_CRITICAL(&s_state_lock);
}

#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
static void state_set_ethernet(bool link, bool ip, bool set_link, bool set_ip)
{
    TaskHandle_t runtime_task;
    portENTER_CRITICAL(&s_state_lock);
    if (set_link) {
        s_state.eth_link = link;
    }
    if (set_ip) {
        s_state.eth_ip = ip;
    }
    runtime_task = s_runtime_task;
    portEXIT_CRITICAL(&s_state_lock);
    if (runtime_task) {
        xTaskNotifyGive(runtime_task);
    }
    if (dongle_m_settings_netmode() == DONGLE_M_NETMODE_ETHERNET) {
        dongle_m_network_state_t state = state_snapshot();
        dongle_m_led_set_ethernet_fault(!state.eth_link || !state.eth_ip);
    }
}
#endif

static esp_netif_t *netif_for_ifkey(const char *ifkey)
{
    return esp_netif_get_handle_from_ifkey(ifkey);
}

#if CONFIG_ESP_BR_DONGLE_M_WEB_GATE
static void dongle_m_web_gate_try_start(void)
{
    ip_event_got_ip_t got_ip;
    int32_t ip_event;
    bool start = false;

    portENTER_CRITICAL(&s_web_gate_lock);
    if (s_web_gate_ot_ready && s_web_gate_has_backbone && !s_web_gate_started) {
        s_web_gate_started = true;
        got_ip = s_web_gate_got_ip;
        ip_event = s_web_gate_ip_event;
        start = true;
    }
    portEXIT_CRITICAL(&s_web_gate_lock);

    if (start) {
        /* OPENTHREAD_EVENT_START is posted after ESP-IDF has initialized the
         * OpenThread platform, instance, and lock. Replaying the confirmed
         * backbone event preserves the upstream Web UI startup path. */
        esp_br_web_start("/spiffs");
        ESP_ERROR_CHECK(esp_event_post(IP_EVENT, ip_event, &got_ip, sizeof(got_ip), portMAX_DELAY));
    }
}

static void dongle_m_web_gate_ot_started(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == OPENTHREAD_EVENT && id == OPENTHREAD_EVENT_START) {
        portENTER_CRITICAL(&s_web_gate_lock);
        s_web_gate_ot_ready = true;
        portEXIT_CRITICAL(&s_web_gate_lock);
        dongle_m_web_gate_try_start();
    }
}

static esp_err_t dongle_m_web_gate_init(void)
{
    esp_vfs_spiffs_conf_t web_storage = {
        .base_path = "/spiffs", .partition_label = "web_storage", .max_files = 10, .format_if_mount_failed = false};

    ESP_RETURN_ON_ERROR(esp_vfs_spiffs_register(&web_storage), TAG, "Failed to mount web storage");
    return esp_event_handler_register(OPENTHREAD_EVENT, OPENTHREAD_EVENT_START, dongle_m_web_gate_ot_started, NULL);
}

static esp_err_t dongle_m_web_gate_select_backbone(esp_netif_t *backbone)
{
    ip_event_got_ip_t got_ip = {.esp_netif = backbone};
    const char *ifkey;
    int32_t ip_event;

    if (backbone == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(esp_netif_get_ip_info(backbone, &got_ip.ip_info), TAG, "Failed to get backbone IP");

    ifkey = esp_netif_get_ifkey(backbone);
    if (ifkey != NULL && strcmp(ifkey, "ETH_DEF") == 0) {
        ip_event = IP_EVENT_ETH_GOT_IP;
    } else if (ifkey != NULL && strcmp(ifkey, "WIFI_STA_DEF") == 0) {
        ip_event = IP_EVENT_STA_GOT_IP;
    } else {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&s_web_gate_lock);
    s_web_gate_got_ip = got_ip;
    s_web_gate_ip_event = ip_event;
    s_web_gate_has_backbone = true;
    portEXIT_CRITICAL(&s_web_gate_lock);
    dongle_m_web_gate_try_start();
    return ESP_OK;
}
#endif

static void ip_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base != IP_EVENT) {
        return;
    }
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
    if (id == IP_EVENT_ETH_LOST_IP) {
        state_set_ethernet(false, false, false, true);
        xEventGroupClearBits(s_events, ETH_READY);
    } else
#endif
    if (data != NULL && (id == IP_EVENT_ETH_GOT_IP || id == IP_EVENT_STA_GOT_IP)) {
        ip_event_got_ip_t *event = data;
        const char *ifkey = esp_netif_get_ifkey(event->esp_netif);
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
        if (id == IP_EVENT_ETH_GOT_IP && ifkey && strcmp(ifkey, "ETH_DEF") == 0) {
            state_set_ethernet(true, true, true, true);
            xEventGroupSetBits(s_events, ETH_READY);
        } else
#endif
        if (id == IP_EVENT_STA_GOT_IP && ifkey && strcmp(ifkey, "WIFI_STA_DEF") == 0) {
            xEventGroupSetBits(s_events, WIFI_READY);
        }
    }
}

#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
static void ethernet_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base != ETH_EVENT) {
        return;
    }
    if (id == ETHERNET_EVENT_START) {
        /* The netif exists from here on, and DHCP only starts after link-up. */
        dongle_m_settings_apply_dhcp_hostname(netif_for_ifkey("ETH_DEF"));
    } else if (id == ETHERNET_EVENT_CONNECTED) {
        state_set_ethernet(true, false, true, false);
        xEventGroupSetBits(s_events, ETH_LINK);
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        state_set_ethernet(false, false, true, true);
        xEventGroupClearBits(s_events, ETH_LINK | ETH_READY);
    }
}

static void ethernet_task(void *arg)
{
    (void)arg;
    esp_err_t err = dongle_eth_link_connect();
    ESP_LOGW(TAG, "Ethernet helper exited: %s", esp_err_to_name(err));
    s_eth_task = NULL;
    vTaskDelete(NULL);
}
#endif

static uint8_t nvs_u8_get(const char *key)
{
    nvs_handle_t handle;
    uint8_t value = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, key, &value);
        nvs_close(handle);
    }
    return value;
}

static void nvs_u8_set(const char *key, uint8_t value)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, key, value);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static uint8_t fail_count_get(void)
{
    return nvs_u8_get(NVS_FAIL_COUNT);
}

static void fail_count_set(uint8_t value)
{
    nvs_u8_set(NVS_FAIL_COUNT, value);
}

static void fail_count_reset(void)
{
    fail_count_set(0);
}

static void remember_ssid(const char *ssid)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_str(handle, NVS_LAST_SSID, ssid);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void reset_if_ssid_changed(const char *ssid)
{
    nvs_handle_t handle;
    char previous[SSID_MAX_LEN] = {0};
    size_t length = sizeof(previous);
    if (!ssid || nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    if (nvs_get_str(handle, NVS_LAST_SSID, previous, &length) == ESP_OK && strcmp(previous, ssid) != 0) {
        fail_count_reset();
        ESP_LOGI(TAG, "Wi-Fi SSID changed; reset failure counter");
    }
    nvs_close(handle);
}

static bool stored_wifi_credentials(char *ssid, char *password)
{
    ssid[0] = password[0] = '\0';
    return esp_ot_wifi_config_get_ssid(ssid) == ESP_OK && ssid[0] != '\0' &&
           esp_ot_wifi_config_get_password(password) == ESP_OK;
}

static bool wifi_start_nonblocking(const char *ssid, const char *password)
{
    wifi_config_t config = {0};
    strncpy((char *)config.sta.ssid, ssid, sizeof(config.sta.ssid) - 1);
    strncpy((char *)config.sta.password, password, sizeof(config.sta.password) - 1);
    example_wifi_start();
    dongle_m_settings_apply_dhcp_hostname(netif_for_ifkey("WIFI_STA_DEF"));
    return example_wifi_sta_do_connect(config, false) == ESP_OK;
}

static provision_result_t provision_wifi(char *ssid, char *password, uint32_t timeout_ms)
{
    provision_result_t result = PROVISION_FAILED;
    TickType_t started = xTaskGetTickCount();

    dongle_m_led_set_interface(DONGLE_M_LED_INTERFACE_SOFTAP);
    if (esp_br_wifi_config_start() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start provisioning SoftAP");
        return PROVISION_FAILED;
    }
    /* Poll in short slices so a late Ethernet lease ends provisioning instead of being ignored. */
    for (;;) {
        esp_err_t err = esp_br_wifi_config_get_configured_wifi(ssid, SSID_MAX_LEN, password, PASSWORD_MAX_LEN,
                                                                PROVISION_POLL_MS);
        if (err == ESP_OK && ssid[0] != '\0') {
            result = PROVISION_WIFI;
            break;
        }
        if (err != ESP_ERR_TIMEOUT) {
            break;
        }
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
        if (xEventGroupGetBits(s_events) & ETH_READY) {
            ESP_LOGI(TAG, "Ethernet became ready during provisioning; leaving SoftAP");
            result = PROVISION_ETHERNET;
            break;
        }
#endif
        if (timeout_ms != 0 && xTaskGetTickCount() - started >= pdMS_TO_TICKS(timeout_ms)) {
            break;
        }
    }
    esp_br_wifi_config_stop();
    return result;
}

static provision_result_t provision_first_time_wifi(char *ssid, char *password)
{
    /* First-time provisioning remains active until the user supplies Wi-Fi or Ethernet becomes ready. */
    return provision_wifi(ssid, password, 0);
}

static provision_result_t provision_recovery_wifi(char *ssid, char *password)
{
    /* Recovery provisioning is deliberately bounded so normal boot retries resume. */
    return provision_wifi(ssid, password, CONFIG_ESP_BR_DONGLE_M_SOFTAP_WINDOW_MS);
}

static bool wait_for(EventBits_t bit, uint32_t timeout_ms)
{
    return (xEventGroupWaitBits(s_events, bit, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms)) & bit) != 0;
}

#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
static bool wait_for_ethernet(void)
{
    /* A missing link falls back quickly. A present link gets a short DHCP wait, or an extended one once this
     * network has been seen to deliver the lease late (switch-side 802.1X/MAB, dynamic VLAN, STP delay). */
    bool slow_network = nvs_u8_get(NVS_SLOW_DHCP) != 0;
    uint32_t dhcp_wait_ms =
        slow_network ? CONFIG_ESP_BR_DONGLE_M_ETHERNET_SLOW_WAIT_MS : CONFIG_ESP_BR_DONGLE_M_ETHERNET_WAIT_MS;

    if (!wait_for(ETH_LINK, CONFIG_ESP_BR_DONGLE_M_ETHERNET_LINK_WAIT_MS)) {
        ESP_LOGI(TAG, "No Ethernet link within %u ms", (unsigned)CONFIG_ESP_BR_DONGLE_M_ETHERNET_LINK_WAIT_MS);
        return false;
    }
    ESP_LOGI(TAG, "Ethernet link up; waiting up to %u ms for IPv4%s", (unsigned)dhcp_wait_ms,
             slow_network ? " (slow DHCP network)" : "");
    if (!wait_for(ETH_READY, dhcp_wait_ms)) {
        ESP_LOGW(TAG, "Ethernet link up but no IPv4 within %u ms", (unsigned)dhcp_wait_ms);
        s_dhcp_timed_out = true;
        if (slow_network) {
            /* Even the extended wait was not enough, so treat Ethernet as failed and use the short wait again. */
            nvs_u8_set(NVS_SLOW_DHCP, 0);
        }
        return false;
    }
    return true;
}

static bool wait_for_ethernet_only(void)
{
    /* Ethernet-only never starts Wi-Fi or the provisioning SoftAP, so it waits for Ethernet as long as it takes.
     * The "dongle netmode" console command stays available to switch modes. */
    ESP_LOGI(TAG, "Ethernet-only mode; waiting for Ethernet without Wi-Fi fallback");
    dongle_m_led_set_ethernet_fault(true);
    while (!wait_for(ETH_READY, ETHERNET_ONLY_REMINDER_MS)) {
        ESP_LOGW(TAG, "Ethernet-only mode; still waiting for an Ethernet IPv4 address");
    }
    return true;
}

static void remember_slow_dhcp(void)
{
    /* Ethernet delivered a lease after the startup wait had given up with the link present. */
    if (s_dhcp_timed_out && nvs_u8_get(NVS_SLOW_DHCP) == 0) {
        ESP_LOGI(TAG, "Ethernet IPv4 arrived after the startup wait; using the extended DHCP wait from now on");
        nvs_u8_set(NVS_SLOW_DHCP, 1);
    }
}

static void request_reboot(const char *message)
{
    portENTER_CRITICAL(&s_state_lock);
    s_state.reboot_pending = true;
    portEXIT_CRITICAL(&s_state_lock);
    ESP_LOGW(TAG, "%s", message);
    vTaskDelay(pdMS_TO_TICKS(250));
    esp_restart();
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}
#endif

static void runtime_monitor_task(void *arg)
{
    (void)arg;
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
    bool usable_tracking = false;
    bool recoveries_reset = false;
    bool cooldown = false;
    TickType_t usable_since = 0;
    TickType_t cooldown_started = 0;
#endif

    for (;;) {
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
        dongle_m_network_state_t state = state_snapshot();
        TickType_t now = xTaskGetTickCount();
        bool ethernet_usable = state.eth_link && state.eth_ip;

        if (!state.reboot_pending && state.selected == DONGLE_M_INFRA_ETHERNET) {
            if (ethernet_usable) {
                if (state.failure_confirming || state.failure_action_handled) {
                    ESP_LOGI(TAG, "Ethernet recovered; failover cancelled");
                }
                portENTER_CRITICAL(&s_state_lock);
                s_state.failure_confirming = false;
                s_state.failure_action_handled = false;
                portEXIT_CRITICAL(&s_state_lock);
                /* Only Ethernet that stays up for a while clears the recovery backoff. */
                if (!usable_tracking) {
                    usable_tracking = true;
                    usable_since = now;
                } else if (!recoveries_reset && now - usable_since >= pdMS_TO_TICKS(ETH_RECOVERY_RESET_MS)) {
                    if (nvs_u8_get(NVS_ETH_RECOVERIES) != 0) {
                        ESP_LOGI(TAG, "Ethernet stable; reset recovery backoff");
                        nvs_u8_set(NVS_ETH_RECOVERIES, 0);
                    }
                    recoveries_reset = true;
                }
            } else if (!state.failure_confirming) {
                usable_tracking = false;
                ESP_LOGW(TAG, "Ethernet lost; starting %u second recovery confirmation",
                         (unsigned)(CONFIG_ESP_BR_DONGLE_M_ETHERNET_FAILURE_CONFIRM_MS / 1000));
                portENTER_CRITICAL(&s_state_lock);
                s_state.failure_confirming = true;
                s_state.failure_action_handled = false;
                s_state.failure_started = now;
                portEXIT_CRITICAL(&s_state_lock);
            } else if (!state.failure_action_handled &&
                       now - state.failure_started >=
                           pdMS_TO_TICKS(CONFIG_ESP_BR_DONGLE_M_ETHERNET_FAILURE_CONFIRM_MS)) {
                char ssid[SSID_MAX_LEN] = {0};
                char password[PASSWORD_MAX_LEN] = {0};
                if (dongle_m_settings_netmode() != DONGLE_M_NETMODE_ETHERNET &&
                    stored_wifi_credentials(ssid, password)) {
                    request_reboot("Ethernet unavailable; saved Wi-Fi available, rebooting for Wi-Fi recovery");
                }
                ESP_LOGW(TAG, "Ethernet unavailable; no Wi-Fi fallback, waiting for Ethernet to return");
                portENTER_CRITICAL(&s_state_lock);
                s_state.failure_action_handled = true;
                portEXIT_CRITICAL(&s_state_lock);
            }
        } else if (!state.reboot_pending && state.selected == DONGLE_M_INFRA_WIFI) {
            if (ethernet_usable && !state.recovery_confirming) {
                ESP_LOGI(TAG, "Ethernet available while Wi-Fi active; starting %u second stability timer",
                         (unsigned)(CONFIG_ESP_BR_DONGLE_M_ETHERNET_RECOVERY_STABLE_MS / 1000));
                portENTER_CRITICAL(&s_state_lock);
                s_state.recovery_confirming = true;
                s_state.recovery_started = now;
                portEXIT_CRITICAL(&s_state_lock);
            } else if (!ethernet_usable && state.recovery_confirming) {
                ESP_LOGI(TAG, "Ethernet recovery cancelled; link lost");
                portENTER_CRITICAL(&s_state_lock);
                s_state.recovery_confirming = false;
                portEXIT_CRITICAL(&s_state_lock);
            } else if (ethernet_usable && state.recovery_confirming &&
                       now - state.recovery_started >=
                           pdMS_TO_TICKS(CONFIG_ESP_BR_DONGLE_M_ETHERNET_RECOVERY_STABLE_MS)) {
                if (cooldown) {
                    if (now - cooldown_started >= pdMS_TO_TICKS(ETH_RECOVERY_COOLDOWN_MS)) {
                        ESP_LOGI(TAG, "Ethernet recovery cooldown expired; allowing one more attempt");
                        nvs_u8_set(NVS_ETH_RECOVERIES, CONFIG_ESP_BR_DONGLE_M_ETHERNET_RECOVERY_MAX - 1);
                        cooldown = false;
                    }
                } else if (nvs_u8_get(NVS_ETH_RECOVERIES) >= CONFIG_ESP_BR_DONGLE_M_ETHERNET_RECOVERY_MAX) {
                    /* Ethernet keeps coming back but does not stay up; keep Thread running over Wi-Fi. */
                    ESP_LOGW(TAG, "Ethernet recovered %u times without staying up; staying on Wi-Fi for %u min",
                             (unsigned)CONFIG_ESP_BR_DONGLE_M_ETHERNET_RECOVERY_MAX,
                             (unsigned)(ETH_RECOVERY_COOLDOWN_MS / 60000));
                    cooldown = true;
                    cooldown_started = now;
                } else {
                    nvs_u8_set(NVS_ETH_RECOVERIES, nvs_u8_get(NVS_ETH_RECOVERIES) + 1);
                    remember_slow_dhcp();
                    request_reboot("Ethernet stable; rebooting to restore preferred Ethernet infrastructure");
                }
            }
        }
#endif

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
    }
}

esp_err_t dongle_m_network_select_backbone(esp_netif_t **backbone)
{
    char ssid[SSID_MAX_LEN] = {0};
    char password[PASSWORD_MAX_LEN] = {0};
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
    dongle_m_netmode_t mode = dongle_m_settings_netmode();
#endif
    provision_result_t provision;
    uint8_t failures;

    if (!backbone) {
        return ESP_ERR_INVALID_ARG;
    }
    *backbone = NULL;
    s_events = xEventGroupCreate();
    if (!s_events) {
        return ESP_ERR_NO_MEM;
    }
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, ip_event_handler, NULL), TAG,
                        "IP event registration failed");
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
    ESP_RETURN_ON_ERROR(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, ethernet_event_handler, NULL), TAG,
                        "Ethernet event registration failed");
#endif
#if CONFIG_ESP_BR_DONGLE_M_WEB_GATE
    ESP_RETURN_ON_ERROR(dongle_m_web_gate_init(), TAG, "Web startup gate initialization failed");
#endif

#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
    /* Dongle uses a single authoritative backbone for each boot. */
    if (mode == DONGLE_M_NETMODE_WIFI) {
        ESP_LOGI(TAG, "Wi-Fi-only mode; Ethernet is not started");
    } else if (xTaskCreate(ethernet_task, "dongle_eth", 4096, NULL, 4, &s_eth_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (mode != DONGLE_M_NETMODE_WIFI &&
        (mode == DONGLE_M_NETMODE_ETHERNET ? wait_for_ethernet_only() : wait_for_ethernet())) {
        *backbone = netif_for_ifkey("ETH_DEF");
        if (*backbone) {
            /* ESP-IDF v5.5 replaced the EMAC's pass-all-multicast default with per-group MAC filters but does not
             * register the IPv6 all-nodes group (ff02::1), so Router Advertisements are dropped (fixed upstream in
             * esp-idf 44c3a5f0, not yet in a tagged release). The EMAC also has only 8 filter slots, fewer than a
             * border router may need, so receive all multicast on the Ethernet backbone as ESP-IDF <= v5.4 did. */
            bool all_multicast = true;
            esp_err_t err = esp_eth_ioctl(esp_netif_get_io_driver(*backbone), ETH_CMD_S_ALL_MULTICAST, &all_multicast);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Failed to enable Ethernet all-multicast reception: %s", esp_err_to_name(err));
            }
        }
        state_set_selected(DONGLE_M_INFRA_ETHERNET);
        dongle_m_led_set_ethernet_fault(false);
        dongle_m_led_set_interface(DONGLE_M_LED_INTERFACE_ETHERNET);
        ESP_LOGI(TAG, "Selected Ethernet backbone");
#if CONFIG_ESP_BR_DONGLE_M_WEB_GATE
        ESP_RETURN_ON_ERROR(dongle_m_web_gate_select_backbone(*backbone), TAG, "Web startup gate selection failed");
#endif
        return *backbone ? ESP_OK : ESP_FAIL;
    }
#endif

    if (!stored_wifi_credentials(ssid, password)) {
        state_set_selected(DONGLE_M_INFRA_PROVISIONING);
        ESP_LOGI(TAG, "No saved Wi-Fi credentials; opening provisioning SoftAP");
        provision = provision_first_time_wifi(ssid, password);
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
        if (provision == PROVISION_ETHERNET) {
            remember_slow_dhcp();
            request_reboot("Ethernet ready during provisioning; rebooting to select Ethernet");
        }
#endif
        if (provision != PROVISION_WIFI) {
            ESP_LOGW(TAG, "Unable to start first-time provisioning; rebooting");
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_restart();
        }
    } else {
        reset_if_ssid_changed(ssid);
    }

    if (wifi_start_nonblocking(ssid, password) && wait_for(WIFI_READY, CONFIG_ESP_BR_DONGLE_M_WIFI_WAIT_MS)) {
        esp_ot_wifi_config_set_ssid(ssid);
        esp_ot_wifi_config_set_password(password);
        remember_ssid(ssid);
        fail_count_reset();
        *backbone = netif_for_ifkey("WIFI_STA_DEF");
        state_set_selected(DONGLE_M_INFRA_WIFI);
        dongle_m_led_set_interface(DONGLE_M_LED_INTERFACE_WIFI);
        ESP_LOGI(TAG, "Selected Wi-Fi backbone");
#if CONFIG_ESP_BR_DONGLE_M_WEB_GATE
        ESP_RETURN_ON_ERROR(dongle_m_web_gate_select_backbone(*backbone), TAG, "Web startup gate selection failed");
#endif
        return *backbone ? ESP_OK : ESP_FAIL;
    }

    failures = fail_count_get();
    if (failures < UINT8_MAX) {
        failures++;
    }
    fail_count_set(failures);
    ESP_LOGW(TAG, "Wi-Fi startup failed; failure count is %u", failures);
    if (failures >= CONFIG_ESP_BR_DONGLE_M_WIFI_FAIL_THRESHOLD) {
        state_set_selected(DONGLE_M_INFRA_PROVISIONING);
        memset(ssid, 0, sizeof(ssid));
        memset(password, 0, sizeof(password));
        /* If Ethernet ends provisioning, the reboot below lets the next boot select it. */
        provision = provision_recovery_wifi(ssid, password);
        if (provision == PROVISION_WIFI) {
            esp_ot_wifi_config_set_ssid(ssid);
            esp_ot_wifi_config_set_password(password);
            remember_ssid(ssid);
            fail_count_reset();
        }
#if CONFIG_ESP_BR_BOARD_HAS_ETHERNET
        else if (provision == PROVISION_ETHERNET) {
            remember_slow_dhcp();
        }
#endif
    }

    ESP_LOGW(TAG, "No selected backbone; rebooting for bounded retry");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_FAIL;
}

esp_err_t dongle_m_network_start_runtime_monitor(void)
{
    dongle_m_network_state_t state = state_snapshot();
    if (state.selected != DONGLE_M_INFRA_ETHERNET && state.selected != DONGLE_M_INFRA_WIFI) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_runtime_task) {
        return ESP_OK;
    }
    return xTaskCreate(runtime_monitor_task, "dongle_net", 4096, NULL, 4, &s_runtime_task) == pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}

#else

const char *dongle_m_network_state_name(void) { return "unsupported"; }

esp_err_t dongle_m_network_select_backbone(esp_netif_t **backbone)
{
    (void)backbone;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t dongle_m_network_start_runtime_monitor(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
