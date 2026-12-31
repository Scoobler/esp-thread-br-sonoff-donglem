/*
 * SPDX-FileCopyrightText: 2026 Sonoff Dongle-M OTBR contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Persisted border router settings, radio/link status and backup/restore over the
 * border router web server.
 */

#include "esp_br_settings.h"
#include "esp_br_settings_dataset.h"
#include "esp_br_http_security.h"

#include <inttypes.h>
#include <errno.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "sdkconfig.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_br_web.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_openthread.h"
#include "esp_openthread_lock.h"
#include "esp_openthread_types.h"
#include "esp_ot_wifi_cmd.h"
#include "esp_system.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "lwip/ip4_addr.h"
#include "lwip/inet.h"
#include "lwip/netif.h"
#include "nvs.h"

#include "openthread/backbone_router_ftd.h"
#include "openthread/border_routing.h"
#include "openthread/dataset.h"
#include "openthread/instance.h"
#include "openthread/ip6.h"
#include "openthread/link.h"
#include "openthread/logging.h"
#include "openthread/message.h"
#include "openthread/nat64.h"
#include "openthread/platform/radio.h"
#include "openthread/srp_server.h"
#include "openthread/thread.h"
#include "openthread/thread_ftd.h"
#if CONFIG_OPENTHREAD_RADIO_TREL
#include "openthread/trel.h"
#endif

#define TAG "br_settings"
#define NVS_NAMESPACE "br_settings"
#define MAX_BODY_LEN 4096
#define WIFI_SSID_MAX_LEN 31
#define WIFI_PASSWORD_MAX_LEN 63
#define BACKUP_FORMAT "dongle-m-backup"
#define BACKUP_VERSION 1
#define JSON_CONTENT_TYPE "application/json"

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
static char s_boot_id[17];
extern bool dongle_m_rcp_manager_exclusive_begin(void);
extern void dongle_m_rcp_manager_exclusive_end(void);
extern bool dongle_m_rcp_manager_mutation_begin(void) __attribute__((weak));
extern void dongle_m_rcp_manager_mutation_end(void) __attribute__((weak));
#endif

static bool management_mutation_begin(void)
{
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    return dongle_m_rcp_manager_mutation_begin == NULL || dongle_m_rcp_manager_mutation_begin();
#else
    return true;
#endif
}

static void management_mutation_end(void)
{
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    if (dongle_m_rcp_manager_mutation_end != NULL) dongle_m_rcp_manager_mutation_end();
#endif
}


static bool request_origin_is_local(httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Origin");
    size_t fetch_len = httpd_req_get_hdr_value_len(req, "Sec-Fetch-Site");
    char origin[192], host[192], fetch[32] = "";
    if (len >= sizeof(origin) || (len != 0 &&
        httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK)) return false;
    if (httpd_req_get_hdr_value_len(req, "Host") == 0 ||
        httpd_req_get_hdr_value_len(req, "Host") >= sizeof(host) ||
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    if (fetch_len >= sizeof(fetch) || (fetch_len != 0 &&
        httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", fetch, sizeof(fetch)) != ESP_OK)) return false;
    return esp_br_settings_http_origin_allowed(len ? origin : NULL, host, fetch_len ? fetch : NULL);
}

static bool request_has_json_content_type(httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (len == 0 || len >= 96) return false;
    char value[96];
    return httpd_req_get_hdr_value_str(req, "Content-Type", value, sizeof(value)) == ESP_OK &&
           esp_br_settings_http_json_content_type(value);
}

/*-----------------------------------------------------------------------------------------------
 Setting definitions
-----------------------------------------------------------------------------------------------*/
typedef enum {
    SETTING_BOOL,
    SETTING_INT,
    SETTING_ENUM,
} setting_type_t;

typedef struct {
    const char *key;
    const char *nvs_key; /* NVS keys are limited to 15 characters */
    const char *group;
    const char *label;
    const char *unit;
    const char *description;
    setting_type_t type;
    int32_t min;
    int32_t max;
    const char *const *options; /* SETTING_ENUM: names of the values min..max */
    bool requires_restart;
    otError (*set)(otInstance *instance, int32_t value);
    otError (*get)(otInstance *instance, int32_t *value);
    void (*clear)(otInstance *instance); /* optional: return to the stack's automatic behaviour */
    /* The ESP border router library changes this setting on role changes, so re-assert overrides afterwards. */
    bool reassert_on_role_change;
    /* The effective stack default when it is set after boot (the recorded value would be misleading). */
    bool has_stack_default;
    int32_t stack_default;
} setting_def_t;

static otError set_retries_direct(otInstance *ins, int32_t v)
{
    otLinkSetMaxFrameRetriesDirect(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_retries_direct(otInstance *ins, int32_t *v)
{
    *v = otLinkGetMaxFrameRetriesDirect(ins);
    return OT_ERROR_NONE;
}

static otError set_retries_indirect(otInstance *ins, int32_t v)
{
    otLinkSetMaxFrameRetriesIndirect(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_retries_indirect(otInstance *ins, int32_t *v)
{
    *v = otLinkGetMaxFrameRetriesIndirect(ins);
    return OT_ERROR_NONE;
}

#if CONFIG_OPENTHREAD_RADIO_TREL
static otError set_trel(otInstance *ins, int32_t v)
{
    otTrelSetEnabled(ins, v != 0);
    return OT_ERROR_NONE;
}

static otError get_trel(otInstance *ins, int32_t *v)
{
    *v = otTrelIsEnabled(ins);
    return OT_ERROR_NONE;
}
#endif

static otError set_router_eligible(otInstance *ins, int32_t v)
{
    return otThreadSetRouterEligible(ins, v != 0);
}

static otError get_router_eligible(otInstance *ins, int32_t *v)
{
    *v = otThreadIsRouterEligible(ins);
    return OT_ERROR_NONE;
}

static otError set_leader_weight(otInstance *ins, int32_t v)
{
    otThreadSetLocalLeaderWeight(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_leader_weight(otInstance *ins, int32_t *v)
{
    *v = otThreadGetLocalLeaderWeight(ins);
    return OT_ERROR_NONE;
}

static otError set_router_jitter(otInstance *ins, int32_t v)
{
    otThreadSetRouterSelectionJitter(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_router_jitter(otInstance *ins, int32_t *v)
{
    *v = otThreadGetRouterSelectionJitter(ins);
    return OT_ERROR_NONE;
}

static otError set_upgrade_threshold(otInstance *ins, int32_t v)
{
    otThreadSetRouterUpgradeThreshold(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_upgrade_threshold(otInstance *ins, int32_t *v)
{
    *v = otThreadGetRouterUpgradeThreshold(ins);
    return OT_ERROR_NONE;
}

static otError set_downgrade_threshold(otInstance *ins, int32_t v)
{
    otThreadSetRouterDowngradeThreshold(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_downgrade_threshold(otInstance *ins, int32_t *v)
{
    *v = otThreadGetRouterDowngradeThreshold(ins);
    return OT_ERROR_NONE;
}

static otError set_network_id_timeout(otInstance *ins, int32_t v)
{
    otThreadSetNetworkIdTimeout(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_network_id_timeout(otInstance *ins, int32_t *v)
{
    *v = otThreadGetNetworkIdTimeout(ins);
    return OT_ERROR_NONE;
}

static otError set_max_children(otInstance *ins, int32_t v)
{
    return otThreadSetMaxAllowedChildren(ins, (uint16_t)v);
}

static otError get_max_children(otInstance *ins, int32_t *v)
{
    *v = otThreadGetMaxAllowedChildren(ins);
    return OT_ERROR_NONE;
}

static otError set_br_enabled(otInstance *ins, int32_t v)
{
    return otBorderRoutingSetEnabled(ins, v != 0);
}

static otError get_br_enabled(otInstance *ins, int32_t *v)
{
    otBorderRoutingState state = otBorderRoutingGetState(ins);
    *v = (state == OT_BORDER_ROUTING_STATE_STOPPED || state == OT_BORDER_ROUTING_STATE_RUNNING);
    return OT_ERROR_NONE;
}

static otError set_rio_preference(otInstance *ins, int32_t v)
{
    otBorderRoutingSetRouteInfoOptionPreference(ins, (otRoutePreference)v);
    return OT_ERROR_NONE;
}

static otError get_rio_preference(otInstance *ins, int32_t *v)
{
    *v = otBorderRoutingGetRouteInfoOptionPreference(ins);
    return OT_ERROR_NONE;
}

static void clear_rio_preference(otInstance *ins)
{
    otBorderRoutingClearRouteInfoOptionPreference(ins);
}

static otError set_route_preference(otInstance *ins, int32_t v)
{
    otBorderRoutingSetRoutePreference(ins, (otRoutePreference)v);
    return OT_ERROR_NONE;
}

static otError get_route_preference(otInstance *ins, int32_t *v)
{
    *v = otBorderRoutingGetRoutePreference(ins);
    return OT_ERROR_NONE;
}

static void clear_route_preference(otInstance *ins)
{
    otBorderRoutingClearRoutePreference(ins);
}

static otError set_dhcp6_pd(otInstance *ins, int32_t v)
{
    otBorderRoutingDhcp6PdSetEnabled(ins, v != 0);
    return OT_ERROR_NONE;
}

static otError get_dhcp6_pd(otInstance *ins, int32_t *v)
{
    *v = otBorderRoutingDhcp6PdGetState(ins) != OT_BORDER_ROUTING_DHCP6_PD_STATE_DISABLED;
    return OT_ERROR_NONE;
}

static otError set_nat64(otInstance *ins, int32_t v)
{
    otNat64SetEnabled(ins, v != 0);
    return OT_ERROR_NONE;
}

static otError get_nat64(otInstance *ins, int32_t *v)
{
    *v = otNat64GetPrefixManagerState(ins) != OT_NAT64_STATE_DISABLED;
    return OT_ERROR_NONE;
}

static otError set_bbr(otInstance *ins, int32_t v)
{
    otBackboneRouterSetEnabled(ins, v != 0);
    return OT_ERROR_NONE;
}

static otError get_bbr(otInstance *ins, int32_t *v)
{
    *v = otBackboneRouterGetState(ins) != OT_BACKBONE_ROUTER_STATE_DISABLED;
    return OT_ERROR_NONE;
}

static otError set_bbr_jitter(otInstance *ins, int32_t v)
{
    otBackboneRouterSetRegistrationJitter(ins, (uint8_t)v);
    return OT_ERROR_NONE;
}

static otError get_bbr_jitter(otInstance *ins, int32_t *v)
{
    *v = otBackboneRouterGetRegistrationJitter(ins);
    return OT_ERROR_NONE;
}

static otError set_ot_log_level(otInstance *ins, int32_t v)
{
    (void)ins;
    return otLoggingSetLevel((otLogLevel)v);
}

static otError get_ot_log_level(otInstance *ins, int32_t *v)
{
    (void)ins;
    *v = otLoggingGetLevel();
    return OT_ERROR_NONE;
}

static otError set_esp_log_level(otInstance *ins, int32_t v)
{
    (void)ins;
    esp_log_level_set("*", (esp_log_level_t)v);
    return OT_ERROR_NONE;
}

static otError get_esp_log_level(otInstance *ins, int32_t *v)
{
    (void)ins;
    *v = esp_log_level_get("*");
    return OT_ERROR_NONE;
}

static const char *const s_route_preference_names[] = {"low", "medium", "high"};
static const char *const s_ot_log_level_names[] = {"none", "crit", "warn", "note", "info", "debg"};
static const char *const s_esp_log_level_names[] = {"none", "error", "warn", "info", "debug", "verbose"};

static const setting_def_t s_settings[] = {
    {"link.max_frame_retries_direct", "retry_direct", "Link", "Max frame retries (direct)", NULL,
     "MAC retransmissions for frames to rx-on neighbors.", SETTING_INT, 0, 15, NULL, false, set_retries_direct,
     get_retries_direct, NULL, false, false, 0},
    {"link.max_frame_retries_indirect", "retry_indirect", "Link", "Max frame retries (indirect)", NULL,
     "MAC retransmissions for frames to sleepy children.", SETTING_INT, 0, 15, NULL, false, set_retries_indirect,
     get_retries_indirect, NULL, false, false, 0},
#if CONFIG_OPENTHREAD_RADIO_TREL
    {"trel.enabled", "trel", "TREL", "TREL (Thread over Ethernet/Wi-Fi)", NULL,
     "Carry Thread frames over the backbone link so border routers on the same LAN stay connected even when "
     "they cannot hear each other over the radio.",
     SETTING_BOOL, 0, 1, NULL, false, set_trel, get_trel, NULL, false, false, 0},
#endif
    {"thread.router_eligible", "router_elig", "Thread", "Router eligible", NULL,
     "Allow this device to become a Thread router or leader.", SETTING_BOOL, 0, 1, NULL, false, set_router_eligible,
     get_router_eligible, NULL, false, false, 0},
    {"thread.leader_weight", "leader_weight", "Thread", "Local leader weight", NULL,
     "Weight used when a new partition is formed. Give the preferred leader the highest weight.", SETTING_INT, 0,
     255, NULL, false, set_leader_weight, get_leader_weight, NULL, false, false, 0},
    {"thread.router_selection_jitter", "router_jitter", "Thread", "Router selection jitter", "s",
     "Random delay before upgrading to or downgrading from router.", SETTING_INT, 1, 255, NULL, false,
     set_router_jitter, get_router_jitter, NULL, false, false, 0},
    {"thread.router_upgrade_threshold", "rtr_upgrade", "Thread", "Router upgrade threshold", "routers",
     "Upgrade to router while the partition has fewer active routers than this.", SETTING_INT, 1, 32, NULL, false,
     set_upgrade_threshold, get_upgrade_threshold, NULL, false, false, 0},
    {"thread.router_downgrade_threshold", "rtr_downgrade", "Thread", "Router downgrade threshold", "routers",
     "Consider downgrading to child while the partition has more active routers than this.", SETTING_INT, 1, 32,
     NULL, false, set_downgrade_threshold, get_downgrade_threshold, NULL, false, false, 0},
    {"thread.network_id_timeout", "netid_timeout", "Thread", "Network ID timeout", "s",
     "Time without leader connectivity before a router forms a new partition.", SETTING_INT, 10, 255, NULL, false,
     set_network_id_timeout, get_network_id_timeout, NULL, false, false, 0},
    {"thread.max_children", "max_children", "Thread", "Maximum children", NULL,
     "Maximum number of end devices attached directly to this router.", SETTING_INT, 1,
     CONFIG_OPENTHREAD_MLE_MAX_CHILDREN, NULL, true, set_max_children, get_max_children, NULL, false, false, 0},
    {"border_routing.enabled", "br_enabled", "Border routing", "Border routing", NULL,
     "Advertise routes between the Thread network and the backbone link.", SETTING_BOOL, 0, 1, NULL, false,
     set_br_enabled, get_br_enabled, NULL, false, false, 0},
    {"border_routing.rio_preference", "br_rio_prf", "Border routing", "RIO preference", NULL,
     "Preference of the Route Information Options advertised to the backbone. Lets LAN hosts prefer one border "
     "router.",
     SETTING_ENUM, -1, 1, s_route_preference_names, false, set_rio_preference, get_rio_preference,
     clear_rio_preference, false, false, 0},
    {"border_routing.route_preference", "br_route_prf", "Border routing", "Network Data route preference", NULL,
     "Preference of the external route this border router publishes in Thread Network Data.", SETTING_ENUM, -1, 1,
     s_route_preference_names, false, set_route_preference, get_route_preference, clear_route_preference, false, false, 0},
    {"border_routing.dhcp6_pd", "br_dhcp6_pd", "Border routing", "DHCPv6 prefix delegation", NULL,
     "Request the OMR prefix from an upstream DHCPv6-PD server instead of generating a ULA prefix.", SETTING_BOOL,
     0, 1, NULL, false, set_dhcp6_pd, get_dhcp6_pd, NULL, false, false, 0},
    {"border_routing.nat64", "nat64", "Border routing", "NAT64 prefix publishing", NULL,
     "Publish a NAT64 prefix in Network Data.", SETTING_BOOL, 0, 1, NULL, false, set_nat64, get_nat64, NULL, true,
     true, 1},
    {"bbr.enabled", "bbr_enabled", "Backbone router", "Backbone Router", NULL,
     "Thread 1.2+ Backbone Router for multicast across the backbone.", SETTING_BOOL, 0, 1, NULL, false, set_bbr,
     get_bbr, NULL, true, true, 1},
    {"bbr.registration_jitter", "bbr_jitter", "Backbone router", "BBR registration jitter", "s",
     "Random delay before registering as Backbone Router.", SETTING_INT, 1, 255, NULL, false, set_bbr_jitter,
     get_bbr_jitter, NULL, false, false, 0},
    {"log.ot_level", "ot_log_level", "Logging", "OpenThread log level", NULL, "OpenThread core log level.",
     SETTING_ENUM, 0, 5, s_ot_log_level_names, false, set_ot_log_level, get_ot_log_level, NULL, false, false, 0},
    {"log.esp_level", "esp_log_level", "Logging", "ESP-IDF log level", NULL,
     "Global ESP-IDF log level for all tags (limited by the build's maximum level).", SETTING_ENUM, 0,
     CONFIG_LOG_MAXIMUM_LEVEL, s_esp_log_level_names, false, set_esp_log_level, get_esp_log_level, NULL, false, false, 0},
};

#define NUM_SETTINGS (sizeof(s_settings) / sizeof(s_settings[0]))

/* All fields below are protected by the OpenThread API lock. */
static int32_t s_override[NUM_SETTINGS];
static bool s_has_override[NUM_SETTINGS];
static int32_t s_default[NUM_SETTINGS];
static bool s_has_default[NUM_SETTINGS];
static otError s_apply_error[NUM_SETTINGS];
static bool s_booted;
/* Published after apply_boot has acquired the OpenThread lock and captured defaults. */
static atomic_bool s_settings_ot_ready;
static bool s_settings_loaded;
static esp_br_settings_device_backup_fn s_device_backup;
static esp_br_settings_device_snapshot_fn s_device_snapshot;
static esp_br_settings_device_restore_fn s_device_restore;
static esp_br_settings_device_describe_fn s_device_describe;
static esp_br_settings_device_update_fn s_device_update;

/*-----------------------------------------------------------------------------------------------
 Settings core
-----------------------------------------------------------------------------------------------*/
static int find_setting(const char *key)
{
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        if (strcmp(s_settings[i].key, key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static esp_err_t read_persisted_settings(bool *has_override, int32_t *override)
{
    if (!has_override || !override) return ESP_ERR_INVALID_ARG;
    memset(has_override, 0, sizeof(bool) * NUM_SETTINGS);
    memset(override, 0, sizeof(int32_t) * NUM_SETTINGS);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        int32_t value;
        err = nvs_get_i32(handle, s_settings[i].nvs_key, &value);
        if (err == ESP_ERR_NVS_NOT_FOUND) continue;
        if (err != ESP_OK || value < s_settings[i].min || value > s_settings[i].max) {
            nvs_close(handle);
            return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
        }
        has_override[i] = true;
        override[i] = value;
    }
    nvs_close(handle);
    return ESP_OK;
}

static esp_err_t persist_setting_value(size_t index, bool has_override, int32_t override)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "Failed to open NVS");
    esp_err_t err = has_override ? nvs_set_i32(handle, s_settings[index].nvs_key, override)
                                 : nvs_erase_key(handle, s_settings[index].nvs_key);
    if (err == ESP_ERR_NVS_NOT_FOUND && !has_override) err = ESP_OK;
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t persist_setting(size_t index)
{
    return persist_setting_value(index, s_has_override[index], s_override[index]);
}

static esp_err_t load_settings(void)
{
    if (s_settings_loaded) return ESP_OK;
    memset(s_has_override, 0, sizeof(s_has_override));
    memset(s_override, 0, sizeof(s_override));
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            s_settings_loaded = true;
            return ESP_OK;
        }
        return err;
    }
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        int32_t value;
        err = nvs_get_i32(handle, s_settings[i].nvs_key, &value);
        if (err == ESP_ERR_NVS_NOT_FOUND) continue;
        if (err != ESP_OK) {
            nvs_close(handle);
            memset(s_has_override, 0, sizeof(s_has_override));
            memset(s_override, 0, sizeof(s_override));
            return err;
        }
        if (value < s_settings[i].min || value > s_settings[i].max) {
            nvs_close(handle);
            memset(s_has_override, 0, sizeof(s_has_override));
            memset(s_override, 0, sizeof(s_override));
            return ESP_ERR_INVALID_STATE;
        }
        s_override[i] = value;
        s_has_override[i] = true;
    }
    nvs_close(handle);
    s_settings_loaded = true;
    return ESP_OK;
}

/* Caller holds the OpenThread lock. */
static otError apply_setting(otInstance *ins, size_t index, bool boot)
{
    const setting_def_t *def = &s_settings[index];
    otError error = OT_ERROR_NONE;

    if (s_has_override[index]) {
        error = def->set(ins, s_override[index]);
    } else if (!boot && def->clear) {
        def->clear(ins);
    } else if (!boot && s_has_default[index]) {
        error = def->set(ins, s_default[index]);
    }
    s_apply_error[index] = error;
    if (error != OT_ERROR_NONE) {
        ESP_LOGW(TAG, "Failed to apply %s: %s", def->key, otThreadErrorToString(error));
    }
    return error;
}

void esp_br_settings_apply_boot(void)
{
    otInstance *ins = esp_openthread_get_instance();
    if (!ins) {
        ESP_LOGW(TAG, "OpenThread is not initialized; settings will be applied at boot later");
        return;
    }

    esp_openthread_lock_acquire(portMAX_DELAY);
#if CONFIG_ESP_BR_SETTINGS_TREL_DEFAULT
    otTrelSetEnabled(ins, true);
#elif CONFIG_OPENTHREAD_RADIO_TREL
    otTrelSetEnabled(ins, false);
#endif
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        int32_t value;
        if (s_settings[i].clear) {
            continue; /* default is the stack's automatic behaviour */
        }
        if (s_settings[i].has_stack_default) {
            s_default[i] = s_settings[i].stack_default;
            s_has_default[i] = true;
        } else if (s_settings[i].get(ins, &value) == OT_ERROR_NONE) {
            s_default[i] = value;
            s_has_default[i] = true;
        }
    }
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        if (s_has_override[i] && apply_setting(ins, i, true) == OT_ERROR_NONE) {
            ESP_LOGI(TAG, "Applied %s = %" PRId32, s_settings[i].key, s_override[i]);
        }
    }
    s_booted = true;
    atomic_store_explicit(&s_settings_ot_ready, true, memory_order_release);
    esp_openthread_lock_release();
}

static cJSON *value_to_json(const setting_def_t *def, int32_t value)
{
    switch (def->type) {
    case SETTING_BOOL:
        return cJSON_CreateBool(value != 0);
    case SETTING_ENUM:
        return cJSON_CreateString(def->options[value - def->min]);
    default:
        return cJSON_CreateNumber(value);
    }
}

/* Parse a JSON value for a setting. Returns false and sets *reason when invalid. */
static bool json_to_value(const setting_def_t *def, const cJSON *item, int32_t *value, const char **reason)
{
    switch (def->type) {
    case SETTING_BOOL:
        if (!cJSON_IsBool(item)) {
            *reason = "expected true or false";
            return false;
        }
        *value = cJSON_IsTrue(item) ? 1 : 0;
        return true;
    case SETTING_ENUM:
        if (cJSON_IsString(item)) {
            for (int32_t v = def->min; v <= def->max; v++) {
                if (strcmp(item->valuestring, def->options[v - def->min]) == 0) {
                    *value = v;
                    return true;
                }
            }
        }
        *reason = "unknown option";
        return false;
    default:
        if (!cJSON_IsNumber(item) || item->valuedouble != (double)(int32_t)item->valuedouble) {
            *reason = "expected an integer";
            return false;
        }
        *value = (int32_t)item->valuedouble;
        if (*value < def->min || *value > def->max) {
            *reason = "out of range";
            return false;
        }
        return true;
    }
}

/* Caller holds the OpenThread lock. */
static cJSON *settings_to_json(otInstance *ins)
{
    cJSON *array = cJSON_CreateArray();
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        const setting_def_t *def = &s_settings[i];
        cJSON *item = cJSON_CreateObject();
        int32_t current;

        cJSON_AddStringToObject(item, "key", def->key);
        cJSON_AddStringToObject(item, "group", def->group);
        cJSON_AddStringToObject(item, "label", def->label);
        cJSON_AddStringToObject(item, "description", def->description);
        cJSON_AddStringToObject(item, "type",
                                def->type == SETTING_BOOL ? "bool" : (def->type == SETTING_ENUM ? "enum" : "int"));
        if (def->unit) {
            cJSON_AddStringToObject(item, "unit", def->unit);
        }
        if (def->type == SETTING_INT) {
            cJSON_AddNumberToObject(item, "min", def->min);
            cJSON_AddNumberToObject(item, "max", def->max);
        } else if (def->type == SETTING_ENUM) {
            cJSON *options = cJSON_AddArrayToObject(item, "options");
            for (int32_t v = def->min; v <= def->max; v++) {
                cJSON_AddItemToArray(options, cJSON_CreateString(def->options[v - def->min]));
            }
        }
        cJSON_AddBoolToObject(item, "requires_restart", def->requires_restart);
        cJSON_AddItemToObject(item, "value", ins && def->get(ins, &current) == OT_ERROR_NONE
                                                     ? value_to_json(def, current)
                                                     : cJSON_CreateNull());
        cJSON_AddItemToObject(item, "configured",
                              s_has_override[i] ? value_to_json(def, s_override[i]) : cJSON_CreateNull());
        cJSON_AddItemToObject(item, "default",
                              def->clear          ? cJSON_CreateString("auto")
                              : s_has_default[i] ? value_to_json(def, s_default[i])
                                                 : cJSON_CreateNull());
        cJSON_AddItemToObject(item, "apply_error", s_apply_error[i] == OT_ERROR_NONE
                                                       ? cJSON_CreateNull()
                                                       : cJSON_CreateString(otThreadErrorToString(s_apply_error[i])));
        cJSON_AddItemToArray(array, item);
    }
    if (s_device_describe) {
        cJSON *device = cJSON_CreateArray();
        if (device && s_device_describe(device) == ESP_OK) {
            cJSON *item;
            cJSON_ArrayForEach(item, device) {
                cJSON_AddItemToArray(array, cJSON_Duplicate(item, true));
            }
        }
        cJSON_Delete(device);
    }
    return array;
}

/*
 * Validate and apply a {key: value|null} object. When replace is true, every setting that is not
 * listed is reset to its default. Invalid input is rejected before anything is changed.
 * Caller holds the OpenThread lock.
 */
static bool update_settings(otInstance *ins, const cJSON *changes, bool replace, cJSON *errors, cJSON *results,
                            bool apply)
{
    int32_t values[NUM_SETTINGS];
    bool present[NUM_SETTINGS] = {false};
    bool clear[NUM_SETTINGS] = {false};
    bool valid = true;
    const cJSON *item;

    cJSON_ArrayForEach(item, changes)
    {
        int index = find_setting(item->string);
        const char *reason = NULL;
        if (index < 0) {
            cJSON_AddStringToObject(errors, item->string, "unknown setting");
            valid = false;
        } else if (cJSON_IsNull(item)) {
            present[index] = true;
            clear[index] = true;
        } else if (json_to_value(&s_settings[index], item, &values[index], &reason)) {
            present[index] = true;
        } else {
            cJSON_AddStringToObject(errors, item->string, reason);
            valid = false;
        }
    }
    if (!valid) {
        return false;
    }

    if (!apply) {
        return true;
    }

    if (!ins && cJSON_GetArraySize(changes) > 0) {
        bool operation_ok = true;
        bool changed[NUM_SETTINGS] = {false};
        bool old_has[NUM_SETTINGS];
        int32_t old_values[NUM_SETTINGS];
        memcpy(old_has, s_has_override, sizeof(old_has));
        memcpy(old_values, s_override, sizeof(old_values));
        for (size_t i = 0; i < NUM_SETTINGS; i++) {
            if (!present[i] && !(replace && s_has_override[i])) continue;
            bool has_override = present[i] && !clear[i];
            if (has_override == s_has_override[i] && (!has_override || values[i] == s_override[i])) continue;
            s_has_override[i] = has_override;
            s_override[i] = has_override ? values[i] : 0;
            esp_err_t err = persist_setting(i);
            if (err != ESP_OK) {
                s_has_override[i] = old_has[i]; s_override[i] = old_values[i];
                cJSON_AddStringToObject(errors, s_settings[i].key, esp_err_to_name(err));
                operation_ok = false;
                continue;
            }
            changed[i] = true;
            cJSON_AddStringToObject(results, s_settings[i].key, "restart_required");
        }
        if (!operation_ok) {
            for (size_t i = NUM_SETTINGS; i-- > 0;) {
                if (!changed[i]) continue;
                s_has_override[i] = old_has[i]; s_override[i] = old_values[i];
                if (persist_setting(i) != ESP_OK)
                    cJSON_AddStringToObject(errors, s_settings[i].key, "rollback_persistence_failed");
            }
        }
        return operation_ok;
    }

    bool operation_ok = true;
    bool changed[NUM_SETTINGS] = {false};
    bool old_has[NUM_SETTINGS];
    int32_t old_values[NUM_SETTINGS];
    memcpy(old_has, s_has_override, sizeof(old_has));
    memcpy(old_values, s_override, sizeof(old_values));
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        if (!present[i] && !(replace && s_has_override[i])) {
            continue;
        }
        bool has_override = present[i] && !clear[i];
        if (has_override == s_has_override[i] && (!has_override || values[i] == s_override[i])) {
            continue;
        }
        bool old_has_override = s_has_override[i];
        int32_t old_override = s_override[i];
        s_has_override[i] = has_override;
        s_override[i] = has_override ? values[i] : 0;
        esp_err_t err = persist_setting(i);
        const char *result;
        if (err != ESP_OK) {
            /* Keep memory consistent with NVS so a retry is not mistaken for "unchanged". */
            s_has_override[i] = old_has_override;
            s_override[i] = old_override;
            result = esp_err_to_name(err);
            cJSON_AddStringToObject(errors, s_settings[i].key, result);
            operation_ok = false;
            changed[i] = false;
        } else if (s_settings[i].requires_restart || !s_booted) {
            result = "restart_required";
            changed[i] = true;
        } else {
            changed[i] = true;
            otError apply_error = apply_setting(ins, i, false);
            result = apply_error == OT_ERROR_NONE ? "applied" : "apply_failed";
            if (apply_error != OT_ERROR_NONE) {
                cJSON_AddStringToObject(errors, s_settings[i].key, otThreadErrorToString(apply_error));
                operation_ok = false;
            }
        }
        cJSON_AddStringToObject(results, s_settings[i].key, result);
    }
    if (!operation_ok) {
        /* Roll back every setting changed by this request, including persisted values. */
        for (size_t i = NUM_SETTINGS; i-- > 0;) {
            if (!changed[i]) {
                continue;
            }
            s_has_override[i] = old_has[i];
            s_override[i] = old_values[i];
            if (persist_setting(i) != ESP_OK) {
                cJSON_AddStringToObject(errors, s_settings[i].key, "rollback_persistence_failed");
            }
            if (!s_settings[i].requires_restart && s_booted) {
                if (apply_setting(ins, i, false) != OT_ERROR_NONE) {
                    cJSON_AddStringToObject(errors, s_settings[i].key, "rollback_application_failed");
                }
            }
        }
    }
    return operation_ok;
}

/* Persist validated overrides without touching OpenThread or its lock-protected cache. This path is used before
 * apply_boot publishes a live stack. The caller restarts before the saved overrides are applied. */
static bool persist_settings_for_restart(const cJSON *changes, bool replace, cJSON *errors, cJSON *results,
                                         bool *rollback_confirmed)
{
    if (rollback_confirmed) *rollback_confirmed = true;
    int32_t values[NUM_SETTINGS] = {0};
    bool present[NUM_SETTINGS] = {false};
    bool clear[NUM_SETTINGS] = {false};
    bool old_has[NUM_SETTINGS];
    int32_t old_values[NUM_SETTINGS];
    bool target_has[NUM_SETTINGS];
    int32_t target_values[NUM_SETTINGS];
    bool written[NUM_SETTINGS] = {false};
    bool valid = true;
    const cJSON *item;

    cJSON_ArrayForEach(item, changes) {
        int index = find_setting(item->string);
        const char *reason = NULL;
        if (index < 0) {
            cJSON_AddStringToObject(errors, item->string, "unknown setting");
            valid = false;
        } else if (cJSON_IsNull(item)) {
            present[index] = true;
            clear[index] = true;
        } else if (json_to_value(&s_settings[index], item, &values[index], &reason)) {
            present[index] = true;
        } else {
            cJSON_AddStringToObject(errors, item->string, reason);
            valid = false;
        }
    }
    if (!valid) return false;
    esp_err_t error = read_persisted_settings(old_has, old_values);
    if (error != ESP_OK) {
        cJSON_AddStringToObject(errors, "settings", esp_err_to_name(error));
        return false;
    }
    memcpy(target_has, old_has, sizeof(target_has));
    memcpy(target_values, old_values, sizeof(target_values));
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        if (present[i]) {
            target_has[i] = !clear[i];
            target_values[i] = clear[i] ? 0 : values[i];
        } else if (replace) {
            target_has[i] = false;
            target_values[i] = 0;
        }
    }
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        if (target_has[i] == old_has[i] && (!target_has[i] || target_values[i] == old_values[i])) continue;
        written[i] = true;
        error = persist_setting_value(i, target_has[i], target_values[i]);
        if (error != ESP_OK) {
            cJSON_AddStringToObject(errors, s_settings[i].key, esp_err_to_name(error));
            for (size_t rollback = NUM_SETTINGS; rollback-- > 0;) {
                if (!written[rollback]) continue;
                if (persist_setting_value(rollback, old_has[rollback], old_values[rollback]) != ESP_OK) {
                    if (rollback_confirmed) *rollback_confirmed = false;
                    cJSON_AddStringToObject(errors, s_settings[rollback].key, "rollback_persistence_failed");
                }
            }
            return false;
        }
        cJSON_AddStringToObject(results, s_settings[i].key, "restart_required");
    }
    return true;
}

/*-----------------------------------------------------------------------------------------------
 Status
-----------------------------------------------------------------------------------------------*/
static void add_hex(cJSON *obj, const char *name, const uint8_t *bytes, size_t len)
{
    char buf[2 * OT_OPERATIONAL_DATASET_MAX_LENGTH + 1];
    if (len * 2 + 1 > sizeof(buf)) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        snprintf(&buf[i * 2], 3, "%02x", bytes[i]);
    }
    buf[len * 2] = '\0';
    cJSON_AddStringToObject(obj, name, buf);
}

static bool backup_section_unavailable(const cJSON *section)
{
    const cJSON *available = section ? cJSON_GetObjectItemCaseSensitive(section, "available") : NULL;
    return available && cJSON_IsFalse(available);
}

static void add_prefix(cJSON *obj, const char *name, const otIp6Prefix *prefix)
{
    char buf[OT_IP6_PREFIX_STRING_SIZE];
    otIp6PrefixToString(prefix, buf, sizeof(buf));
    cJSON_AddStringToObject(obj, name, buf);
}

static double error_rate_percent(uint16_t rate)
{
    return (double)rate * 100.0 / 0xffff;
}

static const char *route_preference_name(otRoutePreference preference)
{
    return (preference >= -1 && preference <= 1) ? s_route_preference_names[preference + 1] : "unknown";
}

static cJSON *status_node(otInstance *ins)
{
    cJSON *node = cJSON_CreateObject();
    cJSON_AddStringToObject(node, "role", otThreadDeviceRoleToString(otThreadGetDeviceRole(ins)));
    cJSON_AddNumberToObject(node, "rloc16", otThreadGetRloc16(ins));
    add_hex(node, "ext_address", otLinkGetExtendedAddress(ins)->m8, OT_EXT_ADDRESS_SIZE);
    cJSON_AddNumberToObject(node, "partition_id", otThreadGetPartitionId(ins));
    cJSON_AddNumberToObject(node, "leader_router_id", otThreadGetLeaderRouterId(ins));
    cJSON_AddNumberToObject(node, "local_leader_weight", otThreadGetLocalLeaderWeight(ins));
    cJSON_AddNumberToObject(node, "free_heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(node, "min_free_heap", esp_get_minimum_free_heap_size());
    return node;
}

static cJSON *status_radio(otInstance *ins)
{
    cJSON *radio = cJSON_CreateObject();
    int8_t value;
    cJSON_AddNumberToObject(radio, "channel", otLinkGetChannel(ins));
    if (otPlatRadioGetTransmitPower(ins, &value) == OT_ERROR_NONE) {
        cJSON_AddNumberToObject(radio, "tx_power", value);
    }
    if (otPlatRadioGetCcaEnergyDetectThreshold(ins, &value) == OT_ERROR_NONE) {
        cJSON_AddNumberToObject(radio, "cca_threshold", value);
    }
    cJSON_AddNumberToObject(radio, "cca_failure_rate_percent", error_rate_percent(otLinkGetCcaFailureRate(ins)));
    cJSON_AddNumberToObject(radio, "receive_sensitivity", otPlatRadioGetReceiveSensitivity(ins));
    cJSON_AddStringToObject(radio, "rcp_version", otPlatRadioGetVersionString(ins));
    return radio;
}

static cJSON *status_mac_counters(otInstance *ins)
{
    const otMacCounters *c = otLinkGetCounters(ins);
    cJSON *obj = cJSON_CreateObject();
#define ADD_COUNTER(name, field) cJSON_AddNumberToObject(obj, name, c->field)
    ADD_COUNTER("tx_total", mTxTotal);
    ADD_COUNTER("tx_unicast", mTxUnicast);
    ADD_COUNTER("tx_broadcast", mTxBroadcast);
    ADD_COUNTER("tx_ack_requested", mTxAckRequested);
    ADD_COUNTER("tx_acked", mTxAcked);
    ADD_COUNTER("tx_retry", mTxRetry);
    ADD_COUNTER("tx_err_cca", mTxErrCca);
    ADD_COUNTER("tx_err_abort", mTxErrAbort);
    ADD_COUNTER("tx_err_busy_channel", mTxErrBusyChannel);
    ADD_COUNTER("tx_direct_max_retry_expiry", mTxDirectMaxRetryExpiry);
    ADD_COUNTER("tx_indirect_max_retry_expiry", mTxIndirectMaxRetryExpiry);
    ADD_COUNTER("rx_total", mRxTotal);
    ADD_COUNTER("rx_unicast", mRxUnicast);
    ADD_COUNTER("rx_broadcast", mRxBroadcast);
    ADD_COUNTER("rx_err_no_frame", mRxErrNoFrame);
    ADD_COUNTER("rx_err_unknown_neighbor", mRxErrUnknownNeighbor);
    ADD_COUNTER("rx_err_invalid_src_addr", mRxErrInvalidSrcAddr);
    ADD_COUNTER("rx_err_sec", mRxErrSec);
    ADD_COUNTER("rx_err_fcs", mRxErrFcs);
    ADD_COUNTER("rx_err_other", mRxErrOther);
    ADD_COUNTER("rx_duplicated", mRxDuplicated);
#undef ADD_COUNTER
    return obj;
}

static cJSON *status_mle_counters(otInstance *ins)
{
    const otMleCounters *c = otThreadGetMleCounters(ins);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "disabled_role", c->mDisabledRole);
    cJSON_AddNumberToObject(obj, "detached_role", c->mDetachedRole);
    cJSON_AddNumberToObject(obj, "child_role", c->mChildRole);
    cJSON_AddNumberToObject(obj, "router_role", c->mRouterRole);
    cJSON_AddNumberToObject(obj, "leader_role", c->mLeaderRole);
    cJSON_AddNumberToObject(obj, "attach_attempts", c->mAttachAttempts);
    cJSON_AddNumberToObject(obj, "partition_id_changes", c->mPartitionIdChanges);
    cJSON_AddNumberToObject(obj, "better_partition_attach_attempts", c->mBetterPartitionAttachAttempts);
    cJSON_AddNumberToObject(obj, "parent_changes", c->mParentChanges);
    return obj;
}

static void add_rssi(cJSON *obj, const char *name, int8_t rssi)
{
    if (rssi == OT_RADIO_RSSI_INVALID) {
        cJSON_AddNullToObject(obj, name);
    } else {
        cJSON_AddNumberToObject(obj, name, rssi);
    }
}

static cJSON *status_neighbors(otInstance *ins)
{
    cJSON *array = cJSON_CreateArray();
    otNeighborInfoIterator iterator = OT_NEIGHBOR_INFO_ITERATOR_INIT;
    otNeighborInfo info;
    while (otThreadGetNextNeighborInfo(ins, &iterator, &info) == OT_ERROR_NONE) {
        cJSON *n = cJSON_CreateObject();
        add_hex(n, "ext_address", info.mExtAddress.m8, OT_EXT_ADDRESS_SIZE);
        cJSON_AddNumberToObject(n, "rloc16", info.mRloc16);
        cJSON_AddStringToObject(n, "role", info.mIsChild ? "child" : "router");
        add_rssi(n, "average_rssi", info.mAverageRssi);
        add_rssi(n, "last_rssi", info.mLastRssi);
        cJSON_AddNumberToObject(n, "link_margin", info.mLinkMargin);
        cJSON_AddNumberToObject(n, "link_quality_in", info.mLinkQualityIn);
        cJSON_AddNumberToObject(n, "frame_error_rate_percent", error_rate_percent(info.mFrameErrorRate));
        cJSON_AddNumberToObject(n, "message_error_rate_percent", error_rate_percent(info.mMessageErrorRate));
        cJSON_AddNumberToObject(n, "age", info.mAge);
        cJSON_AddNumberToObject(n, "connection_time", info.mConnectionTime);
        cJSON_AddNumberToObject(n, "version", info.mVersion);
        cJSON_AddBoolToObject(n, "rx_on_when_idle", info.mRxOnWhenIdle);
        cJSON_AddBoolToObject(n, "full_thread_device", info.mFullThreadDevice);
        cJSON_AddItemToArray(array, n);
    }
    return array;
}

static cJSON *status_routers(otInstance *ins)
{
    cJSON *array = cJSON_CreateArray();
    uint8_t max_router_id = otThreadGetMaxRouterId(ins);
    uint16_t own_rloc16 = otThreadGetRloc16(ins);
    for (uint8_t id = 0; id <= max_router_id; id++) {
        otRouterInfo info;
        if (otThreadGetRouterInfo(ins, id, &info) != OT_ERROR_NONE || !info.mAllocated) {
            continue;
        }
        /* OpenThread reports no extended address or link data for the device's own entry. */
        bool self = info.mRloc16 == own_rloc16;
        cJSON *r = cJSON_CreateObject();
        cJSON_AddNumberToObject(r, "router_id", info.mRouterId);
        cJSON_AddNumberToObject(r, "rloc16", info.mRloc16);
        add_hex(r, "ext_address", self ? otLinkGetExtendedAddress(ins)->m8 : info.mExtAddress.m8,
                OT_EXT_ADDRESS_SIZE);
        cJSON_AddBoolToObject(r, "self", self);
        cJSON_AddNumberToObject(r, "next_hop", info.mNextHop);
        cJSON_AddNumberToObject(r, "path_cost", info.mPathCost);
        cJSON_AddNumberToObject(r, "link_quality_in", info.mLinkQualityIn);
        cJSON_AddNumberToObject(r, "link_quality_out", info.mLinkQualityOut);
        cJSON_AddNumberToObject(r, "age", info.mAge);
        cJSON_AddBoolToObject(r, "link_established", info.mLinkEstablished);
        cJSON_AddItemToArray(array, r);
    }
    return array;
}

static cJSON *status_children(otInstance *ins)
{
    cJSON *array = cJSON_CreateArray();
    uint16_t max_children = otThreadGetMaxAllowedChildren(ins);
    for (uint16_t index = 0; index < max_children; index++) {
        otChildInfo info;
        if (otThreadGetChildInfoByIndex(ins, index, &info) != OT_ERROR_NONE) {
            continue;
        }
        cJSON *c = cJSON_CreateObject();
        cJSON_AddNumberToObject(c, "child_id", info.mChildId);
        cJSON_AddNumberToObject(c, "rloc16", info.mRloc16);
        add_hex(c, "ext_address", info.mExtAddress.m8, OT_EXT_ADDRESS_SIZE);
        cJSON_AddNumberToObject(c, "timeout", info.mTimeout);
        cJSON_AddNumberToObject(c, "age", info.mAge);
        add_rssi(c, "average_rssi", info.mAverageRssi);
        add_rssi(c, "last_rssi", info.mLastRssi);
        cJSON_AddNumberToObject(c, "link_quality_in", info.mLinkQualityIn);
        cJSON_AddNumberToObject(c, "frame_error_rate_percent", error_rate_percent(info.mFrameErrorRate));
        cJSON_AddNumberToObject(c, "message_error_rate_percent", error_rate_percent(info.mMessageErrorRate));
        cJSON_AddNumberToObject(c, "queued_messages", info.mQueuedMessageCnt);
        cJSON_AddNumberToObject(c, "version", info.mVersion);
        cJSON_AddBoolToObject(c, "rx_on_when_idle", info.mRxOnWhenIdle);
        cJSON_AddBoolToObject(c, "full_thread_device", info.mFullThreadDevice);
        cJSON_AddItemToArray(array, c);
    }
    return array;
}

static cJSON *status_trel(otInstance *ins)
{
    cJSON *trel = cJSON_CreateObject();
#if CONFIG_OPENTHREAD_RADIO_TREL
    cJSON_AddBoolToObject(trel, "supported", true);
    cJSON_AddBoolToObject(trel, "enabled", otTrelIsEnabled(ins));
    cJSON_AddNumberToObject(trel, "udp_port", otTrelGetUdpPort(ins));
    cJSON *peers = cJSON_AddArrayToObject(trel, "peers");
    otTrelPeerIterator iterator;
    const otTrelPeer *peer;
    otTrelInitPeerIterator(ins, &iterator);
    while ((peer = otTrelGetNextPeer(ins, &iterator)) != NULL) {
        cJSON *p = cJSON_CreateObject();
        char addr[OT_IP6_SOCK_ADDR_STRING_SIZE];
        add_hex(p, "ext_address", peer->mExtAddress.m8, OT_EXT_ADDRESS_SIZE);
        add_hex(p, "ext_panid", peer->mExtPanId.m8, OT_EXT_PAN_ID_SIZE);
        otIp6SockAddrToString(&peer->mSockAddr, addr, sizeof(addr));
        cJSON_AddStringToObject(p, "address", addr);
        cJSON_AddItemToArray(peers, p);
    }
    const otTrelCounters *counters = otTrelGetCounters(ins);
    if (counters) {
        cJSON *c = cJSON_AddObjectToObject(trel, "counters");
        cJSON_AddNumberToObject(c, "tx_packets", counters->mTxPackets);
        cJSON_AddNumberToObject(c, "tx_bytes", counters->mTxBytes);
        cJSON_AddNumberToObject(c, "tx_failure", counters->mTxFailure);
        cJSON_AddNumberToObject(c, "rx_packets", counters->mRxPackets);
        cJSON_AddNumberToObject(c, "rx_bytes", counters->mRxBytes);
    }
#else
    (void)ins;
    cJSON_AddBoolToObject(trel, "supported", false);
#endif
    return trel;
}

static const char *br_state_name(otBorderRoutingState state)
{
    switch (state) {
    case OT_BORDER_ROUTING_STATE_UNINITIALIZED:
        return "uninitialized";
    case OT_BORDER_ROUTING_STATE_DISABLED:
        return "disabled";
    case OT_BORDER_ROUTING_STATE_STOPPED:
        return "stopped";
    case OT_BORDER_ROUTING_STATE_RUNNING:
        return "running";
    default:
        return "unknown";
    }
}

static const char *dhcp6_pd_state_name(otBorderRoutingDhcp6PdState state)
{
    switch (state) {
    case OT_BORDER_ROUTING_DHCP6_PD_STATE_DISABLED:
        return "disabled";
    case OT_BORDER_ROUTING_DHCP6_PD_STATE_STOPPED:
        return "stopped";
    case OT_BORDER_ROUTING_DHCP6_PD_STATE_RUNNING:
        return "running";
    default:
        return "unknown";
    }
}

static const char *nat64_state_name(otNat64State state)
{
    switch (state) {
    case OT_NAT64_STATE_DISABLED:
        return "disabled";
    case OT_NAT64_STATE_NOT_RUNNING:
        return "not_running";
    case OT_NAT64_STATE_IDLE:
        return "idle";
    case OT_NAT64_STATE_ACTIVE:
        return "active";
    default:
        return "unknown";
    }
}

static const char *bbr_state_name(otBackboneRouterState state)
{
    switch (state) {
    case OT_BACKBONE_ROUTER_STATE_DISABLED:
        return "disabled";
    case OT_BACKBONE_ROUTER_STATE_SECONDARY:
        return "secondary";
    case OT_BACKBONE_ROUTER_STATE_PRIMARY:
        return "primary";
    default:
        return "unknown";
    }
}

static const char *srp_state_name(otSrpServerState state)
{
    switch (state) {
    case OT_SRP_SERVER_STATE_DISABLED:
        return "disabled";
    case OT_SRP_SERVER_STATE_RUNNING:
        return "running";
    case OT_SRP_SERVER_STATE_STOPPED:
        return "stopped";
    default:
        return "unknown";
    }
}

static cJSON *status_border_routing(otInstance *ins)
{
    cJSON *br = cJSON_CreateObject();
    otIp6Prefix prefix;
    otRoutePreference preference;

    cJSON_AddStringToObject(br, "state", br_state_name(otBorderRoutingGetState(ins)));
    if (otBorderRoutingGetOmrPrefix(ins, &prefix) == OT_ERROR_NONE) {
        add_prefix(br, "local_omr_prefix", &prefix);
    }
    if (otBorderRoutingGetFavoredOmrPrefix(ins, &prefix, &preference) == OT_ERROR_NONE) {
        add_prefix(br, "favored_omr_prefix", &prefix);
        cJSON_AddStringToObject(br, "favored_omr_preference", route_preference_name(preference));
    }
    if (otBorderRoutingGetOnLinkPrefix(ins, &prefix) == OT_ERROR_NONE) {
        add_prefix(br, "local_on_link_prefix", &prefix);
    }
    if (otBorderRoutingGetFavoredOnLinkPrefix(ins, &prefix) == OT_ERROR_NONE) {
        add_prefix(br, "favored_on_link_prefix", &prefix);
    }
    cJSON_AddStringToObject(br, "rio_preference",
                            route_preference_name(otBorderRoutingGetRouteInfoOptionPreference(ins)));
    cJSON_AddStringToObject(br, "route_preference", route_preference_name(otBorderRoutingGetRoutePreference(ins)));
    cJSON_AddStringToObject(br, "dhcp6_pd_state", dhcp6_pd_state_name(otBorderRoutingDhcp6PdGetState(ins)));
    cJSON_AddStringToObject(br, "nat64_state", nat64_state_name(otNat64GetPrefixManagerState(ins)));

    cJSON *prefixes = cJSON_AddArrayToObject(br, "prefix_table");
    otBorderRoutingPrefixTableIterator iterator;
    otBorderRoutingPrefixTableEntry entry;
    otBorderRoutingPrefixTableInitIterator(ins, &iterator);
    while (otBorderRoutingGetNextPrefixTableEntry(ins, &iterator, &entry) == OT_ERROR_NONE) {
        cJSON *e = cJSON_CreateObject();
        char router[OT_IP6_ADDRESS_STRING_SIZE];
        add_prefix(e, "prefix", &entry.mPrefix);
        otIp6AddressToString(&entry.mRouter.mAddress, router, sizeof(router));
        cJSON_AddStringToObject(e, "router", router);
        cJSON_AddBoolToObject(e, "on_link", entry.mIsOnLink);
        cJSON_AddNumberToObject(e, "valid_lifetime", entry.mValidLifetime);
        cJSON_AddNumberToObject(e, "preferred_lifetime", entry.mPreferredLifetime);
        cJSON_AddStringToObject(e, "route_preference", route_preference_name(entry.mRoutePreference));
        cJSON_AddItemToArray(prefixes, e);
    }
    return br;
}

static cJSON *status_services(otInstance *ins)
{
    cJSON *services = cJSON_CreateObject();
    cJSON_AddStringToObject(services, "backbone_router", bbr_state_name(otBackboneRouterGetState(ins)));
    cJSON_AddStringToObject(services, "srp_server", srp_state_name(otSrpServerGetState(ins)));
    cJSON_AddNumberToObject(services, "srp_server_port", otSrpServerGetPort(ins));
    return services;
}

/*-----------------------------------------------------------------------------------------------
 Wi-Fi configuration
-----------------------------------------------------------------------------------------------*/
static esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *root);
static cJSON *envelope(int error, cJSON *result, const char *message);
static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message, cJSON *details);
static cJSON *read_json_body(httpd_req_t *req);
static void secure_delete_json(cJSON *item);

static bool wifi_read_metadata(cJSON *result)
{
    char ssid[WIFI_SSID_MAX_LEN + 1] = {0};
    char password[WIFI_PASSWORD_MAX_LEN + 1] = {0};
    bool configured = esp_ot_wifi_config_init() == ESP_OK && esp_ot_wifi_config_get_ssid(ssid) == ESP_OK;
    cJSON_AddBoolToObject(result, "configured", configured);
    if (configured) {
        cJSON_AddStringToObject(result, "ssid", ssid);
        bool password_set = esp_ot_wifi_config_get_password(password) == ESP_OK && password[0] != '\0';
        cJSON_AddBoolToObject(result, "password_set", password_set);
    } else {
        cJSON_AddStringToObject(result, "ssid", "");
        cJSON_AddBoolToObject(result, "password_set", false);
    }
    memset(password, 0, sizeof(password));
    return configured;
}

static esp_err_t wifi_get_handler(httpd_req_t *req)
{
    cJSON *result = cJSON_CreateObject();
    esp_br_settings_management_wifi_get(result);
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Wi-Fi: Success"));
}

static esp_err_t wifi_post_handler_impl(httpd_req_t *req)
{
    cJSON *request = read_json_body(req);
    if (!request) {
        return ESP_OK;
    }
    cJSON *result = cJSON_CreateObject();
    esp_err_t err = esp_br_settings_management_wifi_set(request, result);
    secure_delete_json(request);
    if (err != ESP_OK) {
        const char *message = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result, "error"));
        if (!message) message = "Wi-Fi configuration was not changed";
        cJSON_Delete(result);
        return send_error(req, err == ESP_ERR_INVALID_ARG ? "400 Bad Request" : "500 Internal Server Error",
                          message, NULL);
    }
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Wi-Fi: Saved; reboot required"));
}

/*-----------------------------------------------------------------------------------------------
 Backup and restore
-----------------------------------------------------------------------------------------------*/
/* Caller holds the OpenThread lock. */
static cJSON *create_backup(otInstance *ins, bool include_device, bool include_settings, bool include_dataset,
                            bool include_wifi)
{
    cJSON *backup = cJSON_CreateObject();
    const esp_app_desc_t *app = esp_app_get_description();
    otOperationalDatasetTlvs tlvs;

    cJSON_AddStringToObject(backup, "format", BACKUP_FORMAT);
    cJSON_AddNumberToObject(backup, "version", BACKUP_VERSION);
    cJSON *firmware = cJSON_AddObjectToObject(backup, "firmware");
    cJSON_AddStringToObject(firmware, "project", app->project_name);
    cJSON_AddStringToObject(firmware, "version", app->version);
    cJSON_AddStringToObject(firmware, "idf", app->idf_ver);
    cJSON *sections = cJSON_AddObjectToObject(backup, "sections");
    /* Board-owned settings remain in their existing namespace, but participate through callbacks. */
    if (include_device) {
        cJSON *device = cJSON_AddObjectToObject(sections, "device");
        cJSON_AddBoolToObject(device, "included", true);
        if (!s_device_backup || s_device_backup(device) != ESP_OK) {
            cJSON_AddBoolToObject(device, "available", false);
            cJSON_AddStringToObject(device, "warning", "device settings unavailable");
        }
    }
    if (include_settings) {
        cJSON *settings = cJSON_CreateObject();
        cJSON_AddBoolToObject(settings, "included", true);
        for (size_t i = 0; i < NUM_SETTINGS; i++) {
            if (s_has_override[i]) {
                cJSON_AddItemToObject(settings, s_settings[i].key, value_to_json(&s_settings[i], s_override[i]));
            }
        }
        cJSON_AddItemToObject(sections, "advanced_thread", settings);
    }
    /* Wi-Fi credentials are returned only for the explicit sensitive export. */
    if (include_wifi) {
        cJSON *wifi = cJSON_AddObjectToObject(sections, "wifi");
        cJSON_AddBoolToObject(wifi, "included", true);
        cJSON_AddBoolToObject(wifi, "sensitive", true);
        char ssid[WIFI_SSID_MAX_LEN + 1] = {0};
        char password[WIFI_PASSWORD_MAX_LEN + 1] = {0};
        if (esp_ot_wifi_config_init() == ESP_OK && esp_ot_wifi_config_get_ssid(ssid) == ESP_OK) {
            cJSON_AddStringToObject(wifi, "ssid", ssid);
            if (esp_ot_wifi_config_get_password(password) == ESP_OK) {
                cJSON_AddStringToObject(wifi, "password", password);
                cJSON_AddBoolToObject(wifi, "available", true);
            } else {
                cJSON_AddBoolToObject(wifi, "available", false);
            }
        } else {
            cJSON_AddBoolToObject(wifi, "available", false);
        }
        memset(password, 0, sizeof(password));
    }
    if (include_dataset) {
        cJSON *dataset = cJSON_AddObjectToObject(sections, "active_thread_dataset");
        cJSON_AddBoolToObject(dataset, "included", true);
        cJSON_AddBoolToObject(dataset, "sensitive", true);
        if (ins && otDatasetGetActiveTlvs(ins, &tlvs) == OT_ERROR_NONE) {
            add_hex(dataset, "tlvs", tlvs.mTlvs, tlvs.mLength);
            cJSON_AddBoolToObject(dataset, "available", true);
        } else {
            cJSON_AddBoolToObject(dataset, "available", false);
            cJSON_AddStringToObject(dataset, "warning", "active dataset unavailable");
        }
    }
    return backup;
}

esp_err_t esp_br_settings_management_backup(bool device, bool settings, bool wifi, bool dataset, cJSON **backup)
{
    if (!backup || (!device && !settings && !wifi && !dataset)) return ESP_ERR_INVALID_ARG;
    otInstance *ins = NULL;
    bool locked = dataset && esp_br_settings_openthread_lock_acquire(&ins);
    cJSON *value = create_backup(ins, device, settings, dataset, wifi);
    if (locked) esp_openthread_lock_release();
    if (!value) return ESP_ERR_NO_MEM;
    *backup = value;
    return ESP_OK;
}

esp_err_t esp_br_settings_management_backup_availability(cJSON *result)
{
    if (!result) return ESP_ERR_INVALID_ARG;
    cJSON *sections = cJSON_AddObjectToObject(result, "sections");
    if (!sections) return ESP_ERR_NO_MEM;
    cJSON *device = cJSON_AddObjectToObject(sections, "device");
    cJSON *advanced = cJSON_AddObjectToObject(sections, "advanced_thread");
    cJSON *wifi = cJSON_AddObjectToObject(sections, "wifi");
    cJSON *dataset = cJSON_AddObjectToObject(sections, "active_thread_dataset");
    if (!device || !advanced || !wifi || !dataset) return ESP_ERR_NO_MEM;
    bool wifi_configured = false;
    bool wifi_known = false;
    nvs_handle_t wifi_handle;
    esp_err_t wifi_open = nvs_open("wifi_config", NVS_READONLY, &wifi_handle);
    if (wifi_open == ESP_OK) {
        size_t ssid_length = 0;
        size_t password_length = 0;
        esp_err_t ssid_error = nvs_get_str(wifi_handle, "ssid", NULL, &ssid_length);
        esp_err_t password_error = nvs_get_str(wifi_handle, "password", NULL, &password_length);
        wifi_known = (ssid_error == ESP_OK || ssid_error == ESP_ERR_NVS_NOT_FOUND) &&
                     (password_error == ESP_OK || password_error == ESP_ERR_NVS_NOT_FOUND);
        wifi_configured = wifi_known && ssid_error == ESP_OK && password_error == ESP_OK && ssid_length > 1;
        nvs_close(wifi_handle);
    } else if (wifi_open == ESP_ERR_NVS_NOT_FOUND) {
        wifi_known = true;
    }
    otInstance *ins = esp_openthread_get_instance();
    bool dataset_available = false;
    if (ins && esp_br_settings_openthread_lock_acquire(&ins)) {
        dataset_available = otDatasetIsCommissioned(ins);
        esp_openthread_lock_release();
    }
#define ADD_AVAILABILITY(section, support, available, guidance) do { \
    if (!cJSON_AddBoolToObject((section), "supported", (support)) || \
        !cJSON_AddBoolToObject((section), "available", (available)) || \
        ((guidance) && !cJSON_AddStringToObject((section), "guidance", (guidance)))) return ESP_ERR_NO_MEM; \
} while (0)
    ADD_AVAILABILITY(device, s_device_backup != NULL, s_device_backup != NULL,
                    s_device_backup ? NULL : "Device settings backup is not supported.");
    ADD_AVAILABILITY(advanced, true, true, NULL);
    ADD_AVAILABILITY(wifi, true, wifi_known && wifi_configured,
                     wifi_known ? "No saved Wi-Fi configuration is available to back up." :
                                  "Wi-Fi configuration availability could not be checked.");
    ADD_AVAILABILITY(dataset, true, dataset_available,
                     "An active Thread dataset is not available to back up.");
#undef ADD_AVAILABILITY
    return ESP_OK;
}

esp_err_t esp_br_settings_management_restore_readiness(cJSON *result)
{
    if (!result) return ESP_ERR_INVALID_ARG;
    otInstance *ins = esp_openthread_get_instance();
    bool settings_ot_ready = atomic_load_explicit(&s_settings_ot_ready, memory_order_acquire);
    bool locked = settings_ot_ready && ins && esp_br_settings_openthread_lock_acquire(&ins);
    const char *state = !settings_ot_ready ? "not_initialized" : locked ? "ready" : "lock_unavailable";
    bool commissioned = locked && otDatasetIsCommissioned(ins);
    bool ok = cJSON_AddStringToObject(result, "openthread_state", state) &&
              cJSON_AddBoolToObject(result, "dataset_write_ready", locked) &&
              cJSON_AddBoolToObject(result, "dataset_commissioned", commissioned);
    if (locked) {
        otDeviceRole role = otThreadGetDeviceRole(ins);
        const char *role_name = role == OT_DEVICE_ROLE_DISABLED ? "disabled" :
                                role == OT_DEVICE_ROLE_DETACHED ? "detached" :
                                role == OT_DEVICE_ROLE_CHILD ? "child" :
                                role == OT_DEVICE_ROLE_ROUTER ? "router" :
                                role == OT_DEVICE_ROLE_LEADER ? "leader" : "unknown";
        ok = ok && cJSON_AddStringToObject(result, "thread_role", role_name);
        esp_openthread_lock_release();
    } else {
        ok = ok && cJSON_AddStringToObject(result, "thread_role", "unavailable");
    }
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t esp_br_settings_management_set(const cJSON *changes, cJSON *result, cJSON *errors)
{
    if (!cJSON_IsObject(changes) || !result || !errors) return ESP_ERR_INVALID_ARG;
    cJSON *advanced = cJSON_CreateObject();
    cJSON *device = cJSON_CreateObject();
    if (!advanced || !device) { cJSON_Delete(advanced); cJSON_Delete(device); return ESP_ERR_NO_MEM; }
    const cJSON *item;
    cJSON_ArrayForEach(item, changes) {
        if (strncmp(item->string, "device.", 7) == 0) {
            cJSON_AddItemToObject(device, item->string + 7, cJSON_Duplicate(item, true));
        } else {
            cJSON_AddItemToObject(advanced, item->string, cJSON_Duplicate(item, true));
        }
    }
    otInstance *ins = esp_openthread_get_instance();
    bool valid = true;
    if (advanced->child) valid = update_settings(ins, advanced, false, errors, result, false);
    if (valid && device->child && (!s_device_update || s_device_update(device, result, errors, false) != ESP_OK))
        valid = false;
    bool locked = false;
    if (valid && advanced->child) {
        if (ins) {
            locked = esp_br_settings_openthread_lock_acquire(&ins);
            if (!locked) {
                cJSON_AddStringToObject(errors, "settings", "OpenThread is unavailable");
                valid = false;
            }
        }
    }
    if (valid && advanced->child) {
        valid = update_settings(ins, advanced, false, errors, result, true);
    }
    if (locked) {
        esp_openthread_lock_release();
        locked = false;
    }
    if (valid && device->child && s_device_update(device, result, errors, true) != ESP_OK) valid = false;
    cJSON_Delete(advanced); cJSON_Delete(device);
    return valid ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_br_settings_management_wifi_get(cJSON *result)
{
    if (!result) return ESP_ERR_INVALID_ARG;
    wifi_read_metadata(result);
    return ESP_OK;
}

esp_err_t esp_br_settings_management_wifi_set(const cJSON *request, cJSON *result)
{
    if (!cJSON_IsObject(request) || !result) return ESP_ERR_INVALID_ARG;
    const cJSON *ssid_item = cJSON_GetObjectItemCaseSensitive(request, "ssid");
    const cJSON *password_item = cJSON_GetObjectItemCaseSensitive(request, "password");
    const cJSON *clear_item = cJSON_GetObjectItemCaseSensitive(request, "clear_password");
    bool clear_password = cJSON_IsTrue(clear_item);
    if ((ssid_item && !cJSON_IsString(ssid_item)) || (password_item && !cJSON_IsString(password_item)) ||
        (clear_item && !cJSON_IsBool(clear_item))) {
        cJSON_AddStringToObject(result, "error", "Invalid Wi-Fi configuration");
        return ESP_ERR_INVALID_ARG;
    }
    if (ssid_item && (strlen(ssid_item->valuestring) == 0 || strlen(ssid_item->valuestring) > WIFI_SSID_MAX_LEN)) {
        cJSON_AddStringToObject(result, "error", "Wi-Fi SSID must be 1-31 characters");
        return ESP_ERR_INVALID_ARG;
    }
    if (password_item && strlen(password_item->valuestring) > WIFI_PASSWORD_MAX_LEN) {
        cJSON_AddStringToObject(result, "error", "Wi-Fi password is too long");
        return ESP_ERR_INVALID_ARG;
    }
    if (!ssid_item && !password_item && !clear_password) {
        cJSON_AddStringToObject(result, "error", "Provide an SSID or an explicit password change");
        return ESP_ERR_INVALID_ARG;
    }
    char old_ssid[WIFI_SSID_MAX_LEN + 1] = {0};
    char old_password[WIFI_PASSWORD_MAX_LEN + 1] = {0};
    if (esp_ot_wifi_config_init() != ESP_OK) {
        cJSON_AddStringToObject(result, "error", "Wi-Fi configuration is unavailable");
        return ESP_ERR_INVALID_STATE;
    }
    bool have_old = esp_ot_wifi_config_get_ssid(old_ssid) == ESP_OK;
    bool have_old_password = have_old && esp_ot_wifi_config_get_password(old_password) == ESP_OK;
    if (!ssid_item && !have_old) {
        cJSON_AddStringToObject(result, "error", "An SSID is required before setting a password");
        return ESP_ERR_INVALID_ARG;
    }
    const char *ssid = ssid_item ? ssid_item->valuestring : old_ssid;
    const char *password = password_item ? password_item->valuestring : (clear_password ? "" : NULL);
    esp_err_t error = esp_ot_wifi_config_set_ssid(ssid);
    if (error == ESP_OK && password) error = esp_ot_wifi_config_set_password(password);
    if (error != ESP_OK && have_old) {
        esp_ot_wifi_config_set_ssid(old_ssid);
        if (have_old_password) esp_ot_wifi_config_set_password(old_password);
    } else if (error != ESP_OK) {
        esp_ot_wifi_config_clear();
    }
    memset(old_password, 0, sizeof(old_password));
    if (error == ESP_OK) {
        wifi_read_metadata(result);
        cJSON_AddBoolToObject(result, "restart_required", true);
    } else {
        cJSON_AddStringToObject(result, "error", "Wi-Fi configuration was not changed");
    }
    return error;
}

/* Capture only persistent advanced overrides so a later section failure can be recovered. */
static cJSON *saved_advanced_settings(esp_err_t *error)
{
    bool has_override[NUM_SETTINGS];
    int32_t override[NUM_SETTINGS];
    if (!error) return NULL;
    *error = read_persisted_settings(has_override, override);
    if (*error != ESP_OK) return NULL;
    cJSON *settings = cJSON_CreateObject();
    if (!settings) {
        *error = ESP_ERR_NO_MEM;
        return NULL;
    }
    for (size_t i = 0; i < NUM_SETTINGS; i++) {
        if (has_override[i]) {
            cJSON_AddItemToObject(settings, s_settings[i].key, value_to_json(&s_settings[i], override[i]));
        }
    }
    return settings;
}

static esp_err_t snapshot_wifi_configuration(bool *ssid_configured, char *ssid, size_t ssid_size,
                                             bool *password_configured, char *password, size_t password_size)
{
    if (!ssid_configured || !ssid || !ssid_size || !password_configured || !password || !password_size)
        return ESP_ERR_INVALID_ARG;
    *ssid_configured = false;
    *password_configured = false;
    ssid[0] = '\0';
    password[0] = '\0';
    nvs_handle_t handle;
    esp_err_t err = nvs_open("wifi_config", NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    size_t length = ssid_size;
    err = nvs_get_str(handle, "ssid", ssid, &length);
    if (err == ESP_OK) *ssid_configured = true;
    else if (err != ESP_ERR_NVS_NOT_FOUND) { nvs_close(handle); return err; }
    length = password_size;
    err = nvs_get_str(handle, "password", password, &length);
    if (err == ESP_OK) *password_configured = true;
    else if (err != ESP_ERR_NVS_NOT_FOUND) { nvs_close(handle); return err; }
    nvs_close(handle);
    return ESP_OK;
}

static esp_err_t restore_wifi_snapshot(bool ssid_configured, const char *ssid, bool password_configured,
                                       const char *password)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("wifi_config", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(handle, "ssid");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) {
        err = nvs_erase_key(handle, "password");
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    if (err == ESP_OK && ssid_configured) err = nvs_set_str(handle, "ssid", ssid);
    if (err == ESP_OK && password_configured) err = nvs_set_str(handle, "password", password);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static esp_err_t dataset_get_handler(httpd_req_t *req)
{
    cJSON *result = cJSON_CreateObject();
    esp_err_t error = esp_br_settings_management_dataset_get(result);
    if (error == ESP_ERR_INVALID_STATE) {
        cJSON_Delete(result);
        return send_error(req, "503 Service Unavailable", "Thread is not initialized", NULL);
    }
    if (error != ESP_OK) {
        cJSON_Delete(result);
        return send_error(req, "404 Not Found", "Active dataset is unavailable", NULL);
    }
    if (strstr(req->uri, "include=tlvs") == NULL)
        cJSON_DeleteItemFromObjectCaseSensitive(result, "tlvs");
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Dataset: Success"));
}

static esp_err_t dataset_post_handler_impl(httpd_req_t *req)
{
    cJSON *request = read_json_body(req);
    if (!request) {
        return ESP_OK;
    }
    cJSON *result = cJSON_CreateObject();
    esp_err_t error = esp_br_settings_management_dataset_set(request, result);
    secure_delete_json(request);
    if (error == ESP_ERR_INVALID_STATE) {
        cJSON_Delete(result);
        return send_error(req, "503 Service Unavailable", "Thread is not initialized", NULL);
    }
    if (error == ESP_ERR_INVALID_ARG) {
        cJSON_Delete(result);
        return send_error(req, "400 Bad Request", "Invalid complete Active Dataset", NULL);
    }
    return send_json(req, error == ESP_OK ? "200 OK" : "409 Conflict",
                     envelope(error == ESP_OK ? OT_ERROR_NONE : OT_ERROR_FAILED, result,
                              error == ESP_OK ? "Dataset: Saved" : "Dataset: Failed"));
}

/*-----------------------------------------------------------------------------------------------
 HTTP handlers
-----------------------------------------------------------------------------------------------*/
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

static esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *root)
{
    esp_err_t ret = ESP_FAIL;
    char *body = root ? cJSON_PrintUnformatted(root) : NULL;
    secure_delete_json(root);
    if (!body) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, JSON_CONTENT_TYPE);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ret = httpd_resp_sendstr(req, body);
    memset(body, 0, strlen(body));
    cJSON_free(body);
    return ret;
}

static cJSON *envelope(int error, cJSON *result, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "error", error);
    cJSON_AddItemToObject(root, "result", result ? result : cJSON_CreateNull());
    cJSON_AddStringToObject(root, "message", message);
    return root;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message, cJSON *details)
{
    return send_json(req, status, envelope(OT_ERROR_INVALID_ARGS, details, message));
}

/* Returns a parsed JSON body, or NULL after sending an error response. Empty bodies yield {}. */
static cJSON *read_json_body(httpd_req_t *req)
{
    if (req->content_len == 0) {
        return cJSON_CreateObject();
    }
    if (req->content_len > MAX_BODY_LEN) {
        send_error(req, "413 Payload Too Large", "Request body too large", NULL);
        return NULL;
    }
    char *buf = malloc(req->content_len + 1);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return NULL;
    }
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, buf + received, req->content_len - received);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            free(buf);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to read body");
            return NULL;
        }
        received += n;
    }
    buf[received] = '\0';
    cJSON *json = cJSON_Parse(buf);
    free(buf);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        send_error(req, "400 Bad Request", "Body must be a JSON object", NULL);
        return NULL;
    }
    return json;
}

static esp_err_t settings_get_handler(httpd_req_t *req)
{
    otInstance *ins = esp_openthread_get_instance();
    cJSON *result = cJSON_CreateObject();
    if (ins) esp_openthread_lock_acquire(portMAX_DELAY);
    cJSON_AddItemToObject(result, "settings", settings_to_json(ins));
    if (ins) esp_openthread_lock_release();
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    cJSON_AddStringToObject(result, "boot_id", s_boot_id);
#endif
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Settings: Success"));
}

static esp_err_t settings_post_handler_impl(httpd_req_t *req)
{
    cJSON *request = read_json_body(req);
    if (!request) return ESP_OK;
    otInstance *ins = esp_openthread_get_instance();
    cJSON *errors = cJSON_CreateObject();
    cJSON *results = cJSON_CreateObject();
    bool ok = esp_br_settings_management_set(request, results, errors) == ESP_OK;
    cJSON *settings = NULL;
    if (ok) {
        if (ins) esp_openthread_lock_acquire(portMAX_DELAY);
        settings = settings_to_json(ins);
        if (ins) esp_openthread_lock_release();
    }
    secure_delete_json(request);

    if (!ok) {
        cJSON_Delete(results);
        return send_error(req, "400 Bad Request", "Settings: Invalid", errors);
    }
    cJSON_Delete(errors);
    cJSON *result = cJSON_CreateObject();
    cJSON_AddItemToObject(result, "changes", results);
    cJSON_AddItemToObject(result, "settings", settings);
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Settings: Saved"));
}

static esp_err_t settings_reset_handler_impl(httpd_req_t *req)
{
    cJSON *request = read_json_body(req);
    if (!request) {
        return ESP_OK;
    }
    cJSON *changes = cJSON_CreateObject();
    const cJSON *keys = cJSON_GetObjectItemCaseSensitive(request, "keys");
    const cJSON *key;
    if (keys && !cJSON_IsArray(keys)) {
        cJSON_Delete(changes);
        cJSON_Delete(request);
        return send_error(req, "400 Bad Request", "\"keys\" must be an array of setting keys", NULL);
    }
    cJSON_ArrayForEach(key, keys)
    {
        if (!cJSON_IsString(key)) {
            cJSON_Delete(changes);
            cJSON_Delete(request);
            return send_error(req, "400 Bad Request", "\"keys\" must be an array of setting keys", NULL);
        }
        cJSON_AddNullToObject(changes, key->valuestring);
    }
    bool reset_all = keys == NULL;
    cJSON_Delete(request);

    otInstance *ins = esp_openthread_get_instance();
    cJSON *errors = cJSON_CreateObject();
    cJSON *results = cJSON_CreateObject();
    cJSON *advanced = cJSON_CreateObject();
    cJSON *device = cJSON_CreateObject();
    if (reset_all) {
        cJSON_AddNullToObject(device, "netmode");
        cJSON_AddNullToObject(device, "hostname");
    } else {
        cJSON *item;
        cJSON_ArrayForEach(item, changes) {
            if (strncmp(item->string, "device.", 7) == 0)
                cJSON_AddItemToObject(device, item->string + 7, cJSON_Duplicate(item, true));
            else cJSON_AddItemToObject(advanced, item->string, cJSON_Duplicate(item, true));
        }
    }
    bool ok = true;
    /* Validate every requested key before applying any reset. */
    if (reset_all || cJSON_GetArraySize(advanced) > 0) {
        if (!ins) {
            cJSON_AddStringToObject(errors, "settings", "OpenThread is unavailable");
            ok = false;
        } else {
            esp_openthread_lock_acquire(portMAX_DELAY);
            ok = update_settings(ins, advanced, reset_all, errors, results, false);
            esp_openthread_lock_release();
        }
    }
    if (ok && cJSON_GetArraySize(device) > 0) {
        ok = s_device_update && s_device_update(device, results, errors, false) == ESP_OK;
    }
    if (ok && (reset_all || cJSON_GetArraySize(advanced) > 0)) {
        esp_openthread_lock_acquire(portMAX_DELAY);
        ok = update_settings(ins, advanced, reset_all, errors, results, true);
        esp_openthread_lock_release();
    }
    if (ok && cJSON_GetArraySize(device) > 0) {
        ok = s_device_update(device, results, errors, true) == ESP_OK;
    }
    cJSON *settings = NULL;
    if (ok) {
        if (ins) esp_openthread_lock_acquire(portMAX_DELAY);
        settings = settings_to_json(ins);
        if (ins) esp_openthread_lock_release();
    }
    cJSON_Delete(advanced);
    cJSON_Delete(device);
    cJSON_Delete(changes);

    if (!ok) {
        cJSON_Delete(results);
        return send_error(req, "400 Bad Request", "Settings: Invalid", errors);
    }
    cJSON_Delete(errors);
    cJSON *result = cJSON_CreateObject();
    cJSON_AddItemToObject(result, "changes", results);
    cJSON_AddItemToObject(result, "settings", settings);
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Settings: Reset"));
}

typedef struct {
    multi_heap_info_t internal;
    multi_heap_info_t psram;
    uint32_t system_seconds;
    uint32_t ot_seconds;
    otBufferInfo buffers;
} status_memory_t;

// Use one cJSON node for the snapshot. Only fixed queue names and numbers enter the raw JSON.
// The caller owns the scratch buffer until send_json finishes serializing the response.
static void add_status_memory(cJSON *result, const status_memory_t *m, char *body, size_t capacity)
{
    const struct {
        const char *name;
        const otMessageQueueInfo *info;
    } queues[] = {
        {"6lo_send", &m->buffers.m6loSendQueue},
        {"6lo_reassembly", &m->buffers.m6loReassemblyQueue},
        {"ipv6", &m->buffers.mIp6Queue},
        {"mpl", &m->buffers.mMplQueue},
        {"mle", &m->buffers.mMleQueue},
        {"coap", &m->buffers.mCoapQueue},
        {"coap_secure", &m->buffers.mCoapSecureQueue},
        {"application_coap", &m->buffers.mApplicationCoapQueue},
    };

    int n = snprintf(body, capacity,
                     "{\"system_uptime_s\":%" PRIu32 ",\"ot_uptime_s\":%" PRIu32 ","
                     "\"internal\":{\"free\":%u,\"largest\":%u,\"minimum\":%u},"
                     "\"psram\":{\"available\":%s,\"free\":%u,\"largest\":%u,\"minimum\":%u},"
                     "\"buffers\":{\"total\":%u,\"free\":%u,\"peak_used\":%u},\"queues\":{",
                     m->system_seconds, m->ot_seconds,
                     (unsigned)m->internal.total_free_bytes, (unsigned)m->internal.largest_free_block,
                     (unsigned)m->internal.minimum_free_bytes, heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? "true" : "false",
                     (unsigned)m->psram.total_free_bytes, (unsigned)m->psram.largest_free_block,
                     (unsigned)m->psram.minimum_free_bytes, m->buffers.mTotalBuffers, m->buffers.mFreeBuffers,
                     m->buffers.mMaxUsedBuffers);
    if (n < 0 || (size_t)n >= capacity) return;
    size_t len = n;
    for (size_t i = 0; i < sizeof(queues) / sizeof(queues[0]); ++i) {
        const otMessageQueueInfo *q = queues[i].info;
        n = snprintf(body + len, capacity - len,
                     "%s\"%s\":{\"messages\":%u,\"buffers\":%u,\"bytes\":%" PRIu32 "}",
                     i ? "," : "", queues[i].name, q->mNumMessages, q->mNumBuffers, q->mTotalBytes);
        if (n < 0 || (size_t)n >= capacity - len) return;
        len += n;
    }
    if (capacity - len < 3) return;
    memcpy(body + len, "}}", 3);
    cJSON *raw = cJSON_CreateStringReference(body);
    if (!raw) return;
    raw->type = cJSON_Raw | cJSON_IsReference;
    if (!cJSON_AddItemToObjectCS(result, "memory", raw)) cJSON_Delete(raw);
}

static esp_err_t status_get_handler(httpd_req_t *req)
{
    // Sample before allocating the existing topology and counter trees.
    status_memory_t memory = {0};
    memory.system_seconds = (uint32_t)(esp_timer_get_time() / 1000000);
    heap_caps_get_info(&memory.internal, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_get_info(&memory.psram, MALLOC_CAP_SPIRAM);

    otInstance *ins;
    if (!esp_br_settings_openthread_lock_acquire(&ins)) {
        return send_error(req, "503 Service Unavailable", "Thread is not initialized", NULL);
    }
    memory.ot_seconds = (uint32_t)(otInstanceGetUptime(ins) / 1000);
    otMessageGetBufferInfo(ins, &memory.buffers);
    cJSON *result = cJSON_CreateObject();
    if (!result) {
        esp_openthread_lock_release();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddItemToObject(result, "node", status_node(ins));
    cJSON_AddItemToObject(result, "radio", status_radio(ins));
    cJSON_AddItemToObject(result, "mac_counters", status_mac_counters(ins));
    cJSON_AddItemToObject(result, "mle_counters", status_mle_counters(ins));
    cJSON_AddItemToObject(result, "neighbors", status_neighbors(ins));
    cJSON_AddItemToObject(result, "routers", status_routers(ins));
    cJSON_AddItemToObject(result, "children", status_children(ins));
    cJSON_AddItemToObject(result, "trel", status_trel(ins));
    cJSON_AddItemToObject(result, "border_routing", status_border_routing(ins));
    cJSON_AddItemToObject(result, "services", status_services(ins));
    esp_openthread_lock_release();
    char body[1024];
    add_status_memory(result, &memory, body, sizeof(body));
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Status: Success"));
}

typedef struct {
    cJSON *interfaces;
} network_interfaces_snapshot_t;

/* This mirrors the lwIP netif walk used by the `ot ip print` console command,
 * but returns structured data directly rather than capturing console output.
 * esp_netif_tcpip_exec() runs this while the TCP/IP core owns the netif list. */
static esp_err_t network_interfaces_to_json_tcpip(void *ctx)
{
    network_interfaces_snapshot_t *snapshot = ctx;
    cJSON *interfaces = cJSON_CreateArray();
    if (!interfaces) {
        return ESP_ERR_NO_MEM;
    }
    struct netif *netif;
    NETIF_FOREACH(netif)
    {
        char name[8];
        char ipv4[IP4ADDR_STRLEN_MAX] = "";
        snprintf(name, sizeof(name), "%c%c%u", netif->name[0], netif->name[1], (unsigned int)netif->num);
        if (!ip4_addr_isany_val(*netif_ip4_addr(netif))) {
            ip4addr_ntoa_r(netif_ip4_addr(netif), ipv4, sizeof(ipv4));
        }
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddStringToObject(entry, "name", name);
        cJSON_AddStringToObject(entry, "ipv4", ipv4);
        cJSON *ipv6 = cJSON_AddArrayToObject(entry, "ipv6");
        for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
            if (netif->ip6_addr_state[i] != IP6_ADDR_INVALID) {
                char address[IP6ADDR_STRLEN_MAX];
                if (ip6addr_ntoa_r(ip_2_ip6(&netif->ip6_addr[i]), address, sizeof(address))) {
                    cJSON_AddItemToArray(ipv6, cJSON_CreateString(address));
                }
            }
        }
        cJSON_AddItemToArray(interfaces, entry);
    }
    snapshot->interfaces = interfaces;
    return ESP_OK;
}

static esp_err_t netif_get_handler(httpd_req_t *req)
{
    network_interfaces_snapshot_t snapshot = {0};
    esp_err_t err = esp_netif_tcpip_exec(network_interfaces_to_json_tcpip, &snapshot);
    if (err != ESP_OK || !snapshot.interfaces) {
        cJSON_Delete(snapshot.interfaces);
        return send_error(req, "503 Service Unavailable", "Network interfaces are unavailable", NULL);
    }
    cJSON *result = cJSON_CreateObject();
    cJSON_AddItemToObject(result, "interfaces", snapshot.interfaces);
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, result, "Network interfaces: Success"));
}

static esp_err_t counters_reset_handler_impl(httpd_req_t *req)
{
    otInstance *ins = esp_openthread_get_instance();
    if (!ins) {
        return send_error(req, "503 Service Unavailable", "Thread is not initialized", NULL);
    }
    esp_openthread_lock_acquire(portMAX_DELAY);
    otLinkResetCounters(ins);
    otThreadResetMleCounters(ins);
#if CONFIG_OPENTHREAD_RADIO_TREL
    otTrelResetCounters(ins);
#endif
    esp_openthread_lock_release();
    return send_json(req, "200 OK", envelope(OT_ERROR_NONE, NULL, "Counters: Reset"));
}

static esp_err_t backup_get_handler(httpd_req_t *req)
{
    otInstance *ins = esp_openthread_get_instance();
    char disposition[64];
    bool has_include_query = strstr(req->uri, "include=") != NULL;
    bool include_device = !has_include_query || strstr(req->uri, "include=device") != NULL;
    bool include_settings = !has_include_query || strstr(req->uri, "include=settings") != NULL;
    bool include_dataset = strstr(req->uri, "include=dataset") != NULL;
    bool include_wifi = strstr(req->uri, "include=wifi") != NULL;

    if (has_include_query && !include_device && !include_settings && !include_dataset && !include_wifi) {
        return send_error(req, "400 Bad Request", "Select at least one backup section", NULL);
    }

    cJSON *backup = NULL;
    esp_err_t backup_error = esp_br_settings_management_backup(include_device, include_settings, include_wifi,
                                                               include_dataset, &backup);
    otExtAddress ext = {0};
    if (ins) {
        otInstance *locked_instance = NULL;
        if (!esp_br_settings_openthread_lock_acquire(&locked_instance)) {
            secure_delete_json(backup);
            return send_error(req, "503 Service Unavailable", "Thread is unavailable", NULL);
        }
        ext = *otLinkGetExtendedAddress(locked_instance);
        esp_openthread_lock_release();
    }

    if (backup_error != ESP_OK || !backup) {
        return send_error(req, "409 Conflict", "Selected configuration is unavailable", NULL);
    }
    const cJSON *sections = cJSON_GetObjectItemCaseSensitive(backup, "sections");
    const char *section_names[] = {"device", "advanced_thread", "active_thread_dataset", "wifi"};
    const char *section_labels[] = {"Device settings", "Advanced Thread settings", "Active Thread dataset",
                                    "Wi-Fi configuration"};
    char message[160] = "Selected configuration is unavailable: ";
    size_t prefix_len = strlen(message);
    for (size_t i = 0; i < sizeof(section_names) / sizeof(section_names[0]); i++) {
        if (backup_section_unavailable(cJSON_GetObjectItemCaseSensitive(sections, section_names[i]))) {
            size_t len = strlen(message);
            snprintf(message + len, sizeof(message) - len, "%s%s", len > prefix_len ? ", " : "", section_labels[i]);
        }
    }
    if (strlen(message) > prefix_len) {
        secure_delete_json(backup);
        return send_error(req, "409 Conflict", message, NULL);
    }

    snprintf(disposition, sizeof(disposition), "attachment; filename=\"dongle-m-backup-%02x%02x%02x%02x.json\"",
             ext.m8[4], ext.m8[5], ext.m8[6], ext.m8[7]);
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    return send_json(req, "200 OK", backup);
}

static bool backup_section_included(const cJSON *section, bool default_included)
{
    if (!section || !cJSON_IsObject(section)) {
        return false;
    }
    const cJSON *included = cJSON_GetObjectItemCaseSensitive(section, "included");
    return included ? cJSON_IsBool(included) && cJSON_IsTrue(included) : default_included;
}

static bool backup_section_flags_valid(const cJSON *section)
{
    const cJSON *included = section ? cJSON_GetObjectItemCaseSensitive(section, "included") : NULL;
    const cJSON *available = section ? cJSON_GetObjectItemCaseSensitive(section, "available") : NULL;
    return (!included || cJSON_IsBool(included)) && (!available || cJSON_IsBool(available));
}

static bool restore_option_enabled(const cJSON *options, const char *name)
{
    const cJSON *option = options ? cJSON_GetObjectItemCaseSensitive(options, name) : NULL;
    return !option || cJSON_IsTrue(option);
}

static esp_err_t restore_reply(httpd_req_t *req, cJSON **response, const char **http_status,
                               const char *status, int error, cJSON *result, const char *message)
{
    cJSON *root = envelope(error, result, message);
    if (req) return send_json(req, status, root);
    if (!response || !http_status) { cJSON_Delete(root); return ESP_ERR_INVALID_ARG; }
    *response = root;
    *http_status = status;
    return root ? ESP_OK : ESP_ERR_NO_MEM;
}

/* Restore diagnostics contain only fixed phase/section/reason names and error
 * symbols. Never copy setting keys, values, credentials or backup text here. */
static void restore_set_diagnostic(cJSON *result, const char *phase, const char *section,
                                   const char *reason, esp_err_t error)
{
    if (!result) return;
    cJSON *diagnostic = cJSON_GetObjectItemCaseSensitive(result, "diagnostic");
    if (diagnostic) cJSON_DeleteItemFromObjectCaseSensitive(result, "diagnostic");
    diagnostic = cJSON_AddObjectToObject(result, "diagnostic");
    if (!diagnostic) return;
    cJSON_AddStringToObject(diagnostic, "phase", phase ? phase : "unknown");
    cJSON_AddStringToObject(diagnostic, "section", section ? section : "unknown");
    cJSON_AddStringToObject(diagnostic, "reason", reason ? reason : "operation_failed");
    if (error != ESP_OK) cJSON_AddStringToObject(diagnostic, "code", esp_err_to_name(error));
}

static bool restore_json_shape_valid(const char *json, size_t length)
{
    char stack[8];
    size_t depth = 0;
    bool in_string = false, escaped = false;
    for (size_t i = 0; i < length; i++) {
        char c = json[i];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            else if ((unsigned char)c < 0x20) return false;
            continue;
        }
        if (c == '"') { in_string = true; continue; }
        if (c == '{' || c == '[') {
            if (depth == sizeof(stack)) return false;
            stack[depth++] = c;
        } else if (c == '}' || c == ']') {
            if (depth == 0 || (c == '}' && stack[depth - 1] != '{') ||
                (c == ']' && stack[depth - 1] != '[')) return false;
            depth--;
        }
    }
    return !in_string && !escaped && depth == 0;
}

static bool restore_json_keys_unique(const cJSON *item)
{
    for (const cJSON *node = item; node; node = node->next) {
        if (cJSON_IsObject(node)) {
            for (const cJSON *left = node->child; left; left = left->next) {
                for (const cJSON *right = left->next; right; right = right->next) {
                    if (left->string && right->string && strcmp(left->string, right->string) == 0) return false;
                }
            }
        }
        if (!restore_json_keys_unique(node->child)) return false;
    }
    return true;
}

static esp_err_t restore_execute(httpd_req_t *req, const cJSON *provided, cJSON **response,
                                 const char **http_status)
{
    cJSON *request = provided ? cJSON_Duplicate(provided, true) : (req ? read_json_body(req) : NULL);
    if (!request) {
        return req ? ESP_OK : ESP_ERR_NO_MEM;
    }
    const cJSON *format = cJSON_GetObjectItemCaseSensitive(request, "format");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(request, "version");
    const cJSON *sections = cJSON_GetObjectItemCaseSensitive(request, "sections");
    const cJSON *options = cJSON_GetObjectItemCaseSensitive(request, "restore");
    bool legacy = cJSON_IsString(format) && strcmp(format->valuestring, "esp-br-backup") == 0;
    bool current = cJSON_IsString(format) && strcmp(format->valuestring, BACKUP_FORMAT) == 0;
    cJSON *warnings = cJSON_CreateObject();
    cJSON *errors = cJSON_CreateObject();
    cJSON *changes = cJSON_CreateObject();
    cJSON *result = cJSON_CreateObject();
    const cJSON *settings = NULL, *dataset = NULL, *wifi = NULL, *device = NULL;
    bool want_settings = false, want_dataset = false, want_wifi = false, want_device = false;
    bool valid = restore_json_keys_unique(request) && cJSON_IsNumber(version) && version->valuedouble == (double)BACKUP_VERSION &&
                 (legacy || current);
    const char *invalid_section = "payload";
    const char *invalid_reason = "unsupported_format_or_version";
    esp_err_t invalid_code = ESP_ERR_INVALID_ARG;
    if (current) {
        valid = valid && cJSON_IsObject(sections);
    }
    if (options && !cJSON_IsObject(options)) {
        valid = false;
        invalid_reason = "restore_options_not_object";
    }
    if (!valid) {
        cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation");
        cJSON_AddStringToObject(errors, "restore", "unsupported_backup_format_or_version");
        restore_set_diagnostic(result, "validation", invalid_section, invalid_reason, invalid_code);
        cJSON_AddItemToObject(result, "errors", errors);
        cJSON_AddItemToObject(result, "warnings", warnings);
        secure_delete_json(request); cJSON_Delete(changes);
        return restore_reply(req, response, http_status, "400 Bad Request", OT_ERROR_INVALID_ARGS, result,
                             "Restore: unsupported backup");
    }
    if (current) {
        settings = cJSON_GetObjectItemCaseSensitive(sections, "advanced_thread");
        dataset = cJSON_GetObjectItemCaseSensitive(sections, "active_thread_dataset");
        wifi = cJSON_GetObjectItemCaseSensitive(sections, "wifi");
        device = cJSON_GetObjectItemCaseSensitive(sections, "device");
    } else {
        settings = cJSON_GetObjectItemCaseSensitive(request, "settings");
        dataset = cJSON_GetObjectItemCaseSensitive(request, "dataset");
        wifi = cJSON_GetObjectItemCaseSensitive(request, "wifi");
        device = cJSON_GetObjectItemCaseSensitive(request, "device");
    }
    bool all_types_ok = (!settings || cJSON_IsObject(settings)) && (!dataset || cJSON_IsObject(dataset)) &&
                        (!wifi || cJSON_IsObject(wifi)) && (!device || cJSON_IsObject(device)) &&
                        backup_section_flags_valid(settings) && backup_section_flags_valid(dataset) &&
                        backup_section_flags_valid(wifi) && backup_section_flags_valid(device);
    want_settings = all_types_ok && backup_section_included(settings, true) && restore_option_enabled(options, "settings");
    want_dataset = all_types_ok && backup_section_included(dataset, legacy) && restore_option_enabled(options, "dataset");
    want_wifi = all_types_ok && backup_section_included(wifi, legacy) && restore_option_enabled(options, "wifi");
    want_device = all_types_ok && backup_section_included(device, true) && restore_option_enabled(options, "device");
    if (want_settings && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(settings, "available"))) {
        valid = false; invalid_section = "advanced_thread"; invalid_reason = "section_marked_unavailable";
    }
    if (want_dataset && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(dataset, "available"))) {
        valid = false; invalid_section = "active_thread_dataset"; invalid_reason = "section_marked_unavailable";
    }
    if (want_wifi && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(wifi, "available"))) {
        valid = false; invalid_section = "wifi"; invalid_reason = "section_marked_unavailable";
    }
    if (want_device && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(device, "available"))) {
        valid = false; invalid_section = "device"; invalid_reason = "section_marked_unavailable";
    }
    if (options) {
        const cJSON *option;
        cJSON_ArrayForEach(option, options) {
            if (strcmp(option->string, "settings") != 0 && strcmp(option->string, "dataset") != 0 &&
                strcmp(option->string, "wifi") != 0 && strcmp(option->string, "device") != 0) {
                valid = false;
                invalid_section = "payload"; invalid_reason = "unknown_restore_option";
            } else if (!cJSON_IsBool(option)) {
                valid = false;
                invalid_section = "payload"; invalid_reason = "restore_option_not_boolean";
            }
        }
    }
    if (!all_types_ok) {
        valid = false;
        invalid_section = "payload";
        invalid_reason = "section_shape_or_flags_invalid";
    }
    if (!want_settings && !want_dataset && !want_wifi && !want_device) {
        cJSON_AddStringToObject(errors, "restore", "no sections selected");
        valid = false;
        invalid_section = "payload";
        invalid_reason = "no_sections_selected";
    }

    otOperationalDatasetTlvs tlvs;
    otOperationalDataset parsed;
    char wifi_ssid[WIFI_SSID_MAX_LEN + 1] = {0};
    char wifi_password[WIFI_PASSWORD_MAX_LEN + 1] = {0};
    cJSON *filtered = cJSON_CreateObject();
    cJSON *device_changes = cJSON_CreateObject();
    const char *active = NULL;
    if (valid && want_dataset) {
        active = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(dataset, legacy ? "active" : "tlvs"));
        valid = active && esp_br_settings_parse_dataset_tlvs(active, &tlvs) && esp_br_settings_valid_dataset(&tlvs, &parsed);
        if (!valid) { invalid_section = "active_thread_dataset"; invalid_reason = "dataset_payload_invalid"; }
    }
    if (valid && want_wifi) {
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(wifi, "ssid");
        const cJSON *password = cJSON_GetObjectItemCaseSensitive(wifi, "password");
        valid = cJSON_IsString(ssid) && strlen(ssid->valuestring) > 0 && strlen(ssid->valuestring) <= WIFI_SSID_MAX_LEN &&
                cJSON_IsString(password) && strlen(password->valuestring) <= WIFI_PASSWORD_MAX_LEN;
        if (valid) { strcpy(wifi_ssid, ssid->valuestring); strcpy(wifi_password, password->valuestring); }
        else { invalid_section = "wifi"; invalid_reason = "wifi_payload_invalid"; }
    }
    if (valid && want_settings) {
        const cJSON *item;
        cJSON_ArrayForEach(item, settings) {
            if (strcmp(item->string, "included") == 0 || strcmp(item->string, "sensitive") == 0) continue;
            bool excluded = strcmp(item->string, "radio.tx_power") == 0 || strcmp(item->string, "radio.cca_threshold") == 0 ||
                            strcmp(item->string, "tx_power") == 0 || strcmp(item->string, "cca_threshold") == 0;
            if (excluded) cJSON_AddStringToObject(warnings, item->string, "excluded radio parameter ignored");
            else if (find_setting(item->string) < 0) cJSON_AddStringToObject(warnings, item->string, "unknown or obsolete setting ignored");
            else cJSON_AddItemToObject(filtered, item->string, cJSON_Duplicate(item, true));
        }
    }
    if (valid && want_device) {
        const cJSON *item;
        cJSON_ArrayForEach(item, device) {
            if (strcmp(item->string, "included") != 0 && strcmp(item->string, "sensitive") != 0)
                cJSON_AddItemToObject(device_changes, item->string, cJSON_Duplicate(item, true));
        }
        esp_err_t device_validation = s_device_restore ? s_device_restore(device_changes, warnings, false) : ESP_ERR_NOT_SUPPORTED;
        if (device_validation != ESP_OK) {
            valid = false;
            invalid_section = "device";
            invalid_reason = "device_payload_invalid";
            invalid_code = device_validation;
        }
    }
    otInstance *ins = esp_openthread_get_instance();
    bool settings_ot_ready = atomic_load_explicit(&s_settings_ot_ready, memory_order_acquire);
    /* A non-NULL instance alone does not establish that the OpenThread API
     * lock/task is ready. Check this before any selected section is mutated;
     * otherwise Wi-Fi/device settings could be applied before a dataset
     * operation blocks waiting for a lock that will never become available. */
    if (valid && want_dataset) {
        if (!ins || !esp_br_settings_openthread_lock_acquire(&ins)) {
            cJSON_AddStringToObject(errors, "dataset", "THREAD_UNAVAILABLE");
            valid = false;
            invalid_section = "active_thread_dataset";
            invalid_reason = "thread_instance_or_lock_unavailable";
            invalid_code = ESP_ERR_INVALID_STATE;
        } else {
            esp_openthread_lock_release();
        }
    }
    if (valid && want_settings) {
        bool locked = false;
        if (settings_ot_ready) locked = esp_br_settings_openthread_lock_acquire(&ins);
        if (settings_ot_ready && !locked) {
            cJSON_AddStringToObject(errors, "settings", "OpenThread is unavailable");
            valid = false;
            invalid_section = "advanced_thread";
            invalid_reason = "thread_lock_unavailable";
            invalid_code = ESP_ERR_INVALID_STATE;
        } else {
            /* Value validation is pure and never calls OpenThread. Before apply_boot, the getter may still
             * return its singleton address even though the lock has not been initialized. */
            valid = update_settings(NULL, filtered, true, errors, changes, false);
            if (!valid) { invalid_section = "advanced_thread"; invalid_reason = "advanced_settings_invalid"; }
        }
        if (locked) esp_openthread_lock_release();
    }
    if (!valid) {
        cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation");
        cJSON_AddStringToObject(errors, "restore", "validation_failed");
        restore_set_diagnostic(result, "validation", invalid_section, invalid_reason, invalid_code);
        cJSON_AddItemToObject(result, "errors", errors);
        cJSON_AddItemToObject(result, "warnings", warnings);
        secure_delete_json(request); cJSON_Delete(filtered); cJSON_Delete(device_changes);
        cJSON_AddItemToObject(result, "settings", changes);
        return restore_reply(req, response, http_status, "400 Bad Request", OT_ERROR_INVALID_ARGS,
                             result, "Restore: validation failed");
    }

    cJSON *old_settings = NULL;
    cJSON *old_device = NULL;
    if (want_settings) {
        esp_err_t snapshot_error = ESP_OK;
        bool locked = false;
        if (settings_ot_ready) locked = esp_br_settings_openthread_lock_acquire(&ins);
        if (!settings_ot_ready || locked) {
            old_settings = saved_advanced_settings(&snapshot_error);
            if (locked) esp_openthread_lock_release();
        } else {
            snapshot_error = ESP_ERR_INVALID_STATE;
        }
        if (!old_settings) {
            cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation");
            cJSON_AddStringToObject(errors, "settings", settings_ot_ready && !locked ? "THREAD_UNAVAILABLE" : esp_err_to_name(snapshot_error));
            restore_set_diagnostic(result, "snapshot", "advanced_thread",
                                   settings_ot_ready && !locked ? "thread_lock_unavailable" : "prior_settings_read_failed",
                                   settings_ot_ready && !locked ? ESP_ERR_INVALID_STATE : snapshot_error);
            cJSON_AddItemToObject(result, "errors", errors);
            cJSON_AddItemToObject(result, "warnings", warnings);
            secure_delete_json(request); cJSON_Delete(filtered); cJSON_Delete(device_changes);
            cJSON_Delete(changes); cJSON_Delete(old_device);
            return restore_reply(req, response, http_status, "409 Conflict", OT_ERROR_FAILED, result,
                                 "Restore: rollback snapshot unavailable");
        }
    }
    if (want_device) {
        old_device = cJSON_CreateObject();
        esp_err_t snapshot_error = old_device && (s_device_snapshot || s_device_backup)
                                       ? (s_device_snapshot ? s_device_snapshot(old_device) : s_device_backup(old_device))
                                       : ESP_ERR_NO_MEM;
        if (snapshot_error != ESP_OK) {
            cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation");
            cJSON_AddStringToObject(errors, "device", esp_err_to_name(snapshot_error));
            restore_set_diagnostic(result, "snapshot", "device", "prior_device_settings_read_failed", snapshot_error);
            cJSON_AddItemToObject(result, "errors", errors);
            cJSON_AddItemToObject(result, "warnings", warnings);
            secure_delete_json(request); cJSON_Delete(filtered); cJSON_Delete(device_changes);
            cJSON_Delete(changes); cJSON_Delete(old_settings); cJSON_Delete(old_device);
            return restore_reply(req, response, http_status, "409 Conflict", OT_ERROR_FAILED, result,
                                 "Restore: rollback snapshot unavailable");
        }
    }
    char old_wifi_ssid[WIFI_SSID_MAX_LEN + 1] = {0};
    char old_wifi_password[WIFI_PASSWORD_MAX_LEN + 1] = {0};
    bool old_wifi_configured = false, old_wifi_password_configured = false;
    if (want_wifi) {
        esp_err_t wifi_snapshot_error = snapshot_wifi_configuration(&old_wifi_configured, old_wifi_ssid,
                                                                    sizeof(old_wifi_ssid),
                                                                    &old_wifi_password_configured, old_wifi_password,
                                                                    sizeof(old_wifi_password));
        if (wifi_snapshot_error != ESP_OK) {
            cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation");
            cJSON_AddStringToObject(errors, "wifi", esp_err_to_name(wifi_snapshot_error));
            restore_set_diagnostic(result, "snapshot", "wifi", "prior_wifi_read_failed", wifi_snapshot_error);
            cJSON_AddItemToObject(result, "errors", errors);
            cJSON_AddItemToObject(result, "warnings", warnings);
            secure_delete_json(request); cJSON_Delete(filtered); cJSON_Delete(device_changes);
            cJSON_Delete(changes); cJSON_Delete(old_settings); cJSON_Delete(old_device);
            memset(wifi_password, 0, sizeof(wifi_password));
            return restore_reply(req, response, http_status, "409 Conflict", OT_ERROR_FAILED, result,
                                 "Restore: rollback snapshot unavailable");
        }
    }

    bool ok = true;
    const char *dataset_result = "skipped", *wifi_result = "skipped", *device_result = "skipped";
    bool settings_applied = false, device_applied = false, wifi_applied = false;
    bool wifi_mutation_attempted = false, operation_state_uncertain = false;
    bool rejected_before_mutation = false;
    bool dataset_rollback_confirmed = true;
    if (want_settings) {
        if (!settings_ot_ready) {
            bool settings_rollback_confirmed = true;
            ok = persist_settings_for_restart(filtered, true, errors, changes, &settings_rollback_confirmed);
            settings_applied = ok;
            operation_state_uncertain = !settings_rollback_confirmed;
            if (!ok) {
                restore_set_diagnostic(result, settings_rollback_confirmed ? "persistence" : "rollback",
                                       "advanced_thread", settings_rollback_confirmed ? "settings_persist_failed" :
                                       "settings_persist_and_rollback_failed", ESP_FAIL);
            }
        } else if (esp_br_settings_openthread_lock_acquire(&ins)) {
            ok = update_settings(ins, filtered, true, errors, changes, true);
            esp_openthread_lock_release();
            settings_applied = ok;
            if (!ok) {
                operation_state_uncertain = true;
                bool application_failed = false;
                const cJSON *setting_result;
                cJSON_ArrayForEach(setting_result, changes) {
                    if (cJSON_IsString(setting_result) && strcmp(setting_result->valuestring, "apply_failed") == 0) {
                        application_failed = true;
                        break;
                    }
                }
                restore_set_diagnostic(result, application_failed ? "application" : "persistence", "advanced_thread",
                                       application_failed ? "settings_apply_failed" : "settings_persist_failed", ESP_FAIL);
            }
        } else {
            cJSON_AddStringToObject(errors, "settings", "OpenThread became unavailable");
            rejected_before_mutation = true;
            ok = false;
            restore_set_diagnostic(result, "validation", "advanced_thread", "thread_lock_unavailable",
                                   ESP_ERR_INVALID_STATE);
        }
    }
    if (ok && want_device) {
        esp_err_t device_error = s_device_restore(device_changes, warnings, true);
        ok = device_error == ESP_OK;
        device_applied = ok;
        if (!ok) {
            operation_state_uncertain = true;
            restore_set_diagnostic(result, "persistence", "device", "device_write_failed", device_error);
        }
        device_result = ok ? "applied_after_reboot" : "failed_partial_possible";
    }
    if (ok && want_wifi) {
        wifi_mutation_attempted = true;
        esp_err_t wifi_error = esp_ot_wifi_config_set_ssid(wifi_ssid);
        if (wifi_error == ESP_OK) wifi_error = esp_ot_wifi_config_set_password(wifi_password);
        if (wifi_error != ESP_OK) {
            esp_err_t rollback_error = restore_wifi_snapshot(old_wifi_configured, old_wifi_ssid,
                                                              old_wifi_password_configured, old_wifi_password);
            cJSON_AddStringToObject(errors, "wifi", rollback_error == ESP_OK ?
                                    "persistence_failed_rollback_succeeded" : "persistence_failed_rollback_failed");
            operation_state_uncertain = rollback_error != ESP_OK;
            ok = false; wifi_result = "failed";
            restore_set_diagnostic(result, rollback_error == ESP_OK ? "persistence" : "rollback",
                                   "wifi", rollback_error == ESP_OK ? "wifi_write_failed_rollback_succeeded" :
                                   "wifi_write_and_rollback_failed", rollback_error == ESP_OK ? wifi_error : rollback_error);
        } else { wifi_result = "applied_after_reboot"; wifi_applied = true; }
    }
    if (ok && want_dataset) {
        if (!ins || !esp_br_settings_openthread_lock_acquire(&ins)) {
            cJSON_AddStringToObject(errors, "dataset", "OpenThread became unavailable");
            dataset_result = "thread_unavailable";
            ok = false;
            restore_set_diagnostic(result, "application", "active_thread_dataset",
                                   "thread_unavailable_during_commit", ESP_ERR_INVALID_STATE);
        } else {
            if (esp_br_settings_apply_dataset_locked(ins, &tlvs, &dataset_result) != OT_ERROR_NONE) {
                ok = false;
                dataset_rollback_confirmed = strcmp(dataset_result, "failed_rollback_succeeded") == 0;
                restore_set_diagnostic(result, "application", "active_thread_dataset", dataset_result, ESP_FAIL);
            }
            esp_openthread_lock_release();
        }
    }
    if (!ok && !rejected_before_mutation) {
        bool rollback_ok = dataset_rollback_confirmed;
        if ((wifi_applied || wifi_mutation_attempted) && restore_wifi_snapshot(old_wifi_configured, old_wifi_ssid, old_wifi_password_configured,
                                                  old_wifi_password) != ESP_OK) {
            rollback_ok = false;
            cJSON_AddStringToObject(errors, "wifi", "rollback_failed");
            restore_set_diagnostic(result, "rollback", "wifi", "wifi_rollback_failed", ESP_FAIL);
        }
        if (device_applied && s_device_restore(old_device, warnings, true) != ESP_OK) {
            rollback_ok = false;
            cJSON_AddStringToObject(errors, "device", "rollback_failed");
            restore_set_diagnostic(result, "rollback", "device", "device_rollback_failed", ESP_FAIL);
        }
        if (settings_applied) {
            cJSON *rollback_changes = cJSON_CreateObject();
            bool rolled_back = false;
            if (!settings_ot_ready) {
                bool rollback_confirmed = true;
                rolled_back = persist_settings_for_restart(old_settings, true, errors, rollback_changes,
                                                            &rollback_confirmed) && rollback_confirmed;
            } else {
                bool locked = esp_br_settings_openthread_lock_acquire(&ins);
                rolled_back = locked && update_settings(ins, old_settings, true, errors, rollback_changes, true);
                if (locked) esp_openthread_lock_release();
            }
            if (!rolled_back) {
                rollback_ok = false;
                cJSON_AddStringToObject(errors, "settings", "rollback_failed");
                restore_set_diagnostic(result, "rollback", "advanced_thread", "settings_rollback_failed", ESP_FAIL);
            }
            cJSON_Delete(rollback_changes);
        }
        cJSON_AddStringToObject(result, "rollback", rollback_ok && !operation_state_uncertain ?
                                "attempted_succeeded" : "attempted_failed");
        cJSON_AddStringToObject(result, "outcome", rejected_before_mutation ? "rejected_before_mutation" :
                                rollback_ok && !operation_state_uncertain ? "failed_rolled_back" : "partial_or_unknown");
    } else if (rejected_before_mutation) {
        cJSON_AddStringToObject(result, "outcome", "rejected_before_mutation");
        cJSON_AddStringToObject(result, "rollback", "not_needed");
    } else {
        cJSON_AddStringToObject(result, "outcome", "applied");
    }
    cJSON_AddStringToObject(result, "dataset", dataset_result);
    cJSON_AddStringToObject(result, "wifi", wifi_result);
    cJSON_AddStringToObject(result, "device", device_result);
    cJSON_AddItemToObject(result, "settings", changes);
    cJSON_AddItemToObject(result, "warnings", warnings);
    if (!ok) cJSON_AddItemToObject(result, "errors", errors); else cJSON_Delete(errors);
    cJSON_Delete(old_settings); cJSON_Delete(old_device);
    memset(old_wifi_password, 0, sizeof(old_wifi_password));
    memset(wifi_password, 0, sizeof(wifi_password));
    secure_delete_json(request); cJSON_Delete(filtered); cJSON_Delete(device_changes);
    return restore_reply(req, response, http_status, ok ? "200 OK" : "409 Conflict",
                         ok ? OT_ERROR_NONE : OT_ERROR_FAILED, result,
                         ok ? "Restore: Success" : "Restore: partial failure");
}

static esp_err_t restore_post_handler_impl(httpd_req_t *req)
{
    return restore_execute(req, NULL, NULL, NULL);
}

esp_err_t esp_br_settings_management_restore(const cJSON *request, cJSON **response)
{
    const char *status = NULL;
    if (!request || !response) return ESP_ERR_INVALID_ARG;
    *response = NULL;
    return restore_execute(NULL, request, response, &status);
}

esp_err_t esp_br_settings_management_restore_json(const char *json, size_t length, cJSON **response)
{
    if (!json || !response) return ESP_ERR_INVALID_ARG;
    *response = NULL;
    if (length == 0 || length > ESP_BR_SETTINGS_RESTORE_MAX_JSON_BYTES || !restore_json_shape_valid(json, length)) {
        cJSON *details = cJSON_CreateObject();
        cJSON_AddStringToObject(details, "outcome", "rejected_before_mutation");
        cJSON *errors = cJSON_AddObjectToObject(details, "errors");
        cJSON_AddStringToObject(errors, "restore", "invalid_json_or_shape");
        restore_set_diagnostic(details, "validation", "payload", "invalid_json_or_shape", ESP_ERR_INVALID_ARG);
        *response = envelope(OT_ERROR_INVALID_ARGS, details, "Not a supported backup JSON payload");
        return *response ? ESP_OK : ESP_ERR_NO_MEM;
    }
    char *terminated = malloc(length + 1);
    if (!terminated) return ESP_ERR_NO_MEM;
    memcpy(terminated, json, length); terminated[length] = '\0';
    cJSON *request = cJSON_ParseWithLengthOpts(terminated, length + 1, NULL, true);
    memset(terminated, 0, length + 1); free(terminated);
    if (!request || !cJSON_IsObject(request)) {
        secure_delete_json(request);
        *response = envelope(OT_ERROR_INVALID_ARGS, NULL, "Not a supported backup JSON payload");
        return *response ? ESP_OK : ESP_ERR_NO_MEM;
    }
    const char *status = NULL;
    esp_err_t error = restore_execute(NULL, request, response, &status);
    secure_delete_json(request);
    return error;
}

static esp_err_t send_page(httpd_req_t *req, const char *start, const char *end)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, start, end - start - 1); /* EMBED_TXTFILES appends a NUL */
}

static esp_err_t settings_page_handler(httpd_req_t *req)
{
    extern const char settings_html_start[] asm("_binary_settings_html_start");
    extern const char settings_html_end[] asm("_binary_settings_html_end");
    return send_page(req, settings_html_start, settings_html_end);
}

static esp_err_t radio_page_handler(httpd_req_t *req)
{
    extern const char radio_html_start[] asm("_binary_radio_html_start");
    extern const char radio_html_end[] asm("_binary_radio_html_end");
    return send_page(req, radio_html_start, radio_html_end);
}

typedef struct {
    const char *uri;
    const char *start;
    const char *end;
} web_asset_t;

extern const char extension_js_start[] asm("_binary_extension_js_start");
extern const char extension_js_end[] asm("_binary_extension_js_end");
extern const char backup_crypto_js_start[] asm("_binary_backup_crypto_js_start");
extern const char backup_crypto_js_end[] asm("_binary_backup_crypto_js_end");
extern const char aes_js_start[] asm("_binary_aes_js_start");
extern const char aes_js_end[] asm("_binary_aes_js_end");
extern const char _polyval_js_start[] asm("_binary__polyval_js_start");
extern const char _polyval_js_end[] asm("_binary__polyval_js_end");
extern const char cipher_utils_js_start[] asm("_binary_cipher_utils_js_start");
extern const char cipher_utils_js_end[] asm("_binary_cipher_utils_js_end");
extern const char pbkdf2_js_start[] asm("_binary_pbkdf2_js_start");
extern const char pbkdf2_js_end[] asm("_binary_pbkdf2_js_end");
extern const char hmac_js_start[] asm("_binary_hmac_js_start");
extern const char hmac_js_end[] asm("_binary_hmac_js_end");
extern const char sha2_js_start[] asm("_binary_sha2_js_start");
extern const char sha2_js_end[] asm("_binary_sha2_js_end");
extern const char _md_js_start[] asm("_binary__md_js_start");
extern const char _md_js_end[] asm("_binary__md_js_end");
extern const char _u64_js_start[] asm("_binary__u64_js_start");
extern const char _u64_js_end[] asm("_binary__u64_js_end");
extern const char hash_utils_js_start[] asm("_binary_hash_utils_js_start");
extern const char hash_utils_js_end[] asm("_binary_hash_utils_js_end");

static const web_asset_t s_web_assets[] = {
    {"/br/web-extension.js", extension_js_start, extension_js_end},
    {"/br/backup-crypto.js", backup_crypto_js_start, backup_crypto_js_end},
    {"/crypto/noble-ciphers/aes.js", aes_js_start, aes_js_end},
    {"/crypto/noble-ciphers/_polyval.js", _polyval_js_start, _polyval_js_end},
    {"/crypto/noble-ciphers/cipher_utils.js", cipher_utils_js_start, cipher_utils_js_end},
    {"/crypto/noble-hashes/pbkdf2.js", pbkdf2_js_start, pbkdf2_js_end},
    {"/crypto/noble-hashes/hmac.js", hmac_js_start, hmac_js_end},
    {"/crypto/noble-hashes/sha2.js", sha2_js_start, sha2_js_end},
    {"/crypto/noble-hashes/_md.js", _md_js_start, _md_js_end},
    {"/crypto/noble-hashes/_u64.js", _u64_js_start, _u64_js_end},
    {"/crypto/noble-hashes/hash_utils.js", hash_utils_js_start, hash_utils_js_end},
};

static esp_err_t web_asset_handler(httpd_req_t *req)
{
    for (size_t i = 0; i < sizeof(s_web_assets) / sizeof(s_web_assets[0]); i++) {
        if (strcmp(req->uri, s_web_assets[i].uri) == 0) {
            httpd_resp_set_type(req, "application/javascript");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            return httpd_resp_send(req, s_web_assets[i].start,
                                   s_web_assets[i].end - s_web_assets[i].start - 1);
        }
    }
    return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
}


static esp_err_t mutation_rejected(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, message, HTTPD_RESP_USE_STRLEN);
}

#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
static void restart_device(void *arg)
{
    (void)arg;
    esp_restart();
}

static esp_err_t reboot_handler(httpd_req_t *req)
{
    cJSON *body = read_json_body(req);
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "boot_id"));
    bool confirmed = id && strcmp(id, s_boot_id) == 0 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "confirm"));
    cJSON_Delete(body);
    if (!confirmed) return mutation_rejected(req, "400 Bad Request", "Confirm reboot for the current boot");
    if (!dongle_m_rcp_manager_exclusive_begin()) return mutation_rejected(req, "409 Conflict", "Device busy");

    const esp_timer_create_args_t args = {.callback = restart_device, .name = "br_reboot"};
    esp_timer_handle_t timer;
    if (esp_timer_create(&args, &timer) != ESP_OK) {
        dongle_m_rcp_manager_exclusive_end();
        return mutation_rejected(req, "500 Internal Server Error", "Cannot prepare reboot");
    }
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, JSON_CONTENT_TYPE);
    esp_err_t err = httpd_resp_sendstr(req, "{\"error\":0}");
    // Keep exclusive ownership until reset. Never arm the timer after a failed send.
    if (err == ESP_OK) err = esp_timer_start_once(timer, 500000);
    if (err != ESP_OK) {
        esp_timer_delete(timer);
        dongle_m_rcp_manager_exclusive_end();
    }
    return err;
}
#endif

static esp_err_t state_change_handler(httpd_req_t *req)
{
    bool json = strcmp(req->uri, "/br/status/counters/reset") != 0;
    if (!request_origin_is_local(req)) return mutation_rejected(req, "403 Forbidden", "Cross-origin mutation refused");
    if (json && !request_has_json_content_type(req)) return mutation_rejected(req, "400 Bad Request", "Content-Type must be application/json");
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    if (strcmp(req->uri, "/br/reboot") == 0) return reboot_handler(req);
#endif
    if (!management_mutation_begin()) return mutation_rejected(req, "409 Conflict", "RCP update is active");
    esp_err_t result;
    if (strcmp(req->uri, "/br/settings") == 0) result = settings_post_handler_impl(req);
    else if (strcmp(req->uri, "/br/settings/reset") == 0) result = settings_reset_handler_impl(req);
    else if (strcmp(req->uri, "/br/wifi") == 0) result = wifi_post_handler_impl(req);
    else if (strcmp(req->uri, "/br/dataset") == 0) result = dataset_post_handler_impl(req);
    else if (strcmp(req->uri, "/br/status/counters/reset") == 0) result = counters_reset_handler_impl(req);
    else if (strcmp(req->uri, "/br/restore") == 0) result = restore_post_handler_impl(req);
    else result = httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    management_mutation_end();
    return result;
}

static const httpd_uri_t s_uri_handlers[] = {
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    {.uri = "/br/reboot", .method = HTTP_POST, .handler = state_change_handler},
#endif
    {.uri = "/br/settings", .method = HTTP_GET, .handler = settings_get_handler},
    {.uri = "/br/settings", .method = HTTP_POST, .handler = state_change_handler},
    {.uri = "/br/settings/reset", .method = HTTP_POST, .handler = state_change_handler},
    {.uri = "/br/wifi", .method = HTTP_GET, .handler = wifi_get_handler},
    {.uri = "/br/wifi", .method = HTTP_POST, .handler = state_change_handler},
    {.uri = "/br/dataset", .method = HTTP_GET, .handler = dataset_get_handler},
    {.uri = "/br/dataset", .method = HTTP_POST, .handler = state_change_handler},
    {.uri = "/br/status", .method = HTTP_GET, .handler = status_get_handler},
    {.uri = "/br/netif", .method = HTTP_GET, .handler = netif_get_handler},
    {.uri = "/br/status/counters/reset", .method = HTTP_POST, .handler = state_change_handler},
    {.uri = "/br/backup", .method = HTTP_GET, .handler = backup_get_handler},
    {.uri = "/br/restore", .method = HTTP_POST, .handler = state_change_handler},
    {.uri = "/settings.html", .method = HTTP_GET, .handler = settings_page_handler},
    {.uri = "/radio.html", .method = HTTP_GET, .handler = radio_page_handler},
    {.uri = "/br/web-extension.js", .method = HTTP_GET, .handler = web_asset_handler},
    {.uri = "/br/backup-crypto.js", .method = HTTP_GET, .handler = web_asset_handler},
    {.uri = "/crypto/*", .method = HTTP_GET, .handler = web_asset_handler},
};

static esp_err_t register_uri_handlers(void *server, void *ctx)
{
    (void)ctx;
    for (size_t i = 0; i < sizeof(s_uri_handlers) / sizeof(s_uri_handlers[0]); i++) {
        ESP_RETURN_ON_ERROR(httpd_register_uri_handler((httpd_handle_t)server, &s_uri_handlers[i]), TAG,
                            "Failed to register %s", s_uri_handlers[i].uri);
    }
    return ESP_OK;
}

static void role_changed_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    otInstance *ins = esp_openthread_get_instance();
    if (!ins) {
        return;
    }

    /* Runs after the ESP border router library's state callback, which re-enables BBR and NAT64. */
    esp_openthread_lock_acquire(portMAX_DELAY);
    for (size_t i = 0; s_booted && i < NUM_SETTINGS; i++) {
        if (s_settings[i].reassert_on_role_change && s_has_override[i]) {
            apply_setting(ins, i, true);
        }
    }
    esp_openthread_lock_release();
}

esp_err_t esp_br_settings_init(void)
{
#if CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M
    snprintf(s_boot_id, sizeof(s_boot_id), "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
#endif
    esp_err_t load_error = load_settings();
    if (load_error != ESP_OK) {
        ESP_LOGE(TAG, "Persisted settings could not be loaded: %s", esp_err_to_name(load_error));
    }
    ESP_RETURN_ON_ERROR(
        esp_event_handler_register(OPENTHREAD_EVENT, OPENTHREAD_EVENT_ROLE_CHANGED, role_changed_handler, NULL), TAG,
        "Failed to register role change handler");
    ESP_RETURN_ON_ERROR(esp_br_web_register_html_script("/br/web-extension.js"), TAG,
                        "Failed to register WebUI compatibility script");
    return esp_br_web_register_extension(register_uri_handlers, NULL,
                                         sizeof(s_uri_handlers) / sizeof(s_uri_handlers[0]));
}

esp_err_t esp_br_settings_register_device_handlers(esp_br_settings_device_backup_fn backup,
                                                    esp_br_settings_device_restore_fn restore)
{
    if (s_device_backup || s_device_restore || !backup || !restore) {
        return ESP_ERR_INVALID_STATE;
    }
    s_device_backup = backup;
    s_device_restore = restore;
    return ESP_OK;
}

esp_err_t esp_br_settings_register_device_snapshot(esp_br_settings_device_snapshot_fn snapshot)
{
    if (s_device_snapshot || !snapshot) return ESP_ERR_INVALID_STATE;
    s_device_snapshot = snapshot;
    return ESP_OK;
}

esp_err_t esp_br_settings_register_device_settings(esp_br_settings_device_describe_fn describe,
                                                    esp_br_settings_device_update_fn update)
{
    if (s_device_describe || s_device_update || !describe || !update) {
        return ESP_ERR_INVALID_STATE;
    }
    s_device_describe = describe;
    s_device_update = update;
    return ESP_OK;
}

static void console_print_json(cJSON *json)
{
    char *text = cJSON_PrintUnformatted(json);
    if (text) {
        printf("%s\n", text);
        cJSON_free(text);
    }
    cJSON_Delete(json);
}

esp_err_t esp_br_settings_console_show(const char *key)
{
    otInstance *ins = esp_openthread_get_instance();
    esp_openthread_lock_acquire(portMAX_DELAY);
    cJSON *all = settings_to_json(ins);
    esp_openthread_lock_release();
    if (!all) {
        return ESP_ERR_NO_MEM;
    }
    if (!key) {
        console_print_json(all);
        return ESP_OK;
    }
    cJSON *match = NULL;
    cJSON *item;
    cJSON_ArrayForEach(item, all)
    {
        if (strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "key")), key) == 0) {
            match = cJSON_Duplicate(item, true);
            break;
        }
    }
    cJSON_Delete(all);
    if (!match) {
        printf("Unknown setting: %s\n", key);
        return ESP_ERR_NOT_FOUND;
    }
    console_print_json(match);
    return ESP_OK;
}

esp_err_t esp_br_settings_console_set(const char *key, const char *value)
{
    if (!key || !value || strlen(key) == 0 || strlen(value) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *item = NULL;
    if (strncmp(key, "device.", 7) == 0 && s_device_update) {
        /* Board-owned values are strings/enums; never infer a number from their first character. */
        item = cJSON_CreateString(value);
        cJSON *device = cJSON_CreateObject();
        cJSON_AddItemToObject(device, key + 7, item);
        cJSON *errors = cJSON_CreateObject();
        cJSON *results = cJSON_CreateObject();
        esp_err_t err = s_device_update(device, results, errors, false);
        if (err == ESP_OK) err = s_device_update(device, results, errors, true);
        console_print_json(err == ESP_OK ? results : errors);
        cJSON_Delete(err == ESP_OK ? errors : results);
        cJSON_Delete(device);
        return err;
    }
    int index = find_setting(key);
    if (index < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    const setting_def_t *def = &s_settings[index];
    if (def->type == SETTING_BOOL) {
        if (strcmp(value, "true") == 0) item = cJSON_CreateTrue();
        else if (strcmp(value, "false") == 0) item = cJSON_CreateFalse();
    } else if (def->type == SETTING_ENUM) {
        item = cJSON_CreateString(value);
    } else {
        char *end = NULL;
        errno = 0;
        long parsed = strtol(value, &end, 10);
        if (errno == 0 && end != value && *end == '\0' && parsed >= INT32_MIN && parsed <= INT32_MAX) {
            item = cJSON_CreateNumber((double)parsed);
        }
    }
    if (!item) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *changes = cJSON_CreateObject();
    cJSON_AddItemToObject(changes, key, item);
    cJSON *errors = cJSON_CreateObject();
    cJSON *results = cJSON_CreateObject();
    otInstance *ins = esp_openthread_get_instance();
    esp_openthread_lock_acquire(portMAX_DELAY);
    bool ok = update_settings(ins, changes, false, errors, results, true);
    esp_openthread_lock_release();
    cJSON_Delete(changes);
    if (!ok) {
        console_print_json(errors);
        cJSON_Delete(results);
        return ESP_ERR_INVALID_ARG;
    }
    console_print_json(results);
    cJSON_Delete(errors);
    return ESP_OK;
}

esp_err_t esp_br_settings_console_reset(const char *key)
{
    if (!key || strlen(key) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *changes = cJSON_CreateObject();
    cJSON_AddNullToObject(changes, key);
    if (strncmp(key, "device.", 7) == 0 && s_device_update) {
        cJSON *device = cJSON_CreateObject();
        cJSON_AddItemToObject(device, key + 7, cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(changes, key), true));
        cJSON *errors = cJSON_CreateObject();
        cJSON *results = cJSON_CreateObject();
        esp_err_t err = s_device_update(device, results, errors, false);
        if (err == ESP_OK) err = s_device_update(device, results, errors, true);
        console_print_json(err == ESP_OK ? results : errors);
        cJSON_Delete(err == ESP_OK ? errors : results);
        cJSON_Delete(device);
        cJSON_Delete(changes);
        return err;
    }
    cJSON *errors = cJSON_CreateObject();
    cJSON *results = cJSON_CreateObject();
    otInstance *ins = esp_openthread_get_instance();
    esp_openthread_lock_acquire(portMAX_DELAY);
    bool ok = update_settings(ins, changes, false, errors, results, true);
    esp_openthread_lock_release();
    cJSON_Delete(changes);
    if (!ok) {
        console_print_json(errors);
        cJSON_Delete(results);
        return ESP_ERR_INVALID_ARG;
    }
    console_print_json(results);
    cJSON_Delete(errors);
    return ESP_OK;
}

esp_err_t esp_br_settings_console_wifi(const char *operation, const char *ssid, const char *password)
{
    cJSON *result = cJSON_CreateObject();
    esp_err_t err = ESP_OK;
    if (strcmp(operation, "show") == 0) {
        wifi_read_metadata(result);
    } else if (strcmp(operation, "set") == 0) {
        if (!ssid || strlen(ssid) == 0 || strlen(ssid) > WIFI_SSID_MAX_LEN || !password ||
            strlen(password) > WIFI_PASSWORD_MAX_LEN) {
            err = ESP_ERR_INVALID_ARG;
        } else {
            err = esp_ot_wifi_config_init();
            if (err == ESP_OK) err = esp_ot_wifi_config_set_ssid(ssid);
            if (err == ESP_OK) err = esp_ot_wifi_config_set_password(password);
            cJSON_AddStringToObject(result, "status", err == ESP_OK ? "saved_restart_required" : "failed");
        }
    } else if (strcmp(operation, "clear") == 0) {
        err = esp_ot_wifi_config_init();
        if (err == ESP_OK) err = esp_ot_wifi_config_clear();
        cJSON_AddStringToObject(result, "status", err == ESP_OK ? "cleared_restart_required" : "failed");
    } else {
        err = ESP_ERR_INVALID_ARG;
    }
    console_print_json(result);
    return err;
}

esp_err_t esp_br_settings_console_dataset(const char *operation, const char *tlvs_hex)
{
    otInstance *ins = NULL;
    if (!esp_br_settings_openthread_lock_acquire(&ins)) return ESP_ERR_INVALID_STATE;
    cJSON *result = cJSON_CreateObject();
    otOperationalDatasetTlvs tlvs;
    otOperationalDataset parsed;
    esp_err_t err = ESP_OK;
    if (strcmp(operation, "show") == 0 || strcmp(operation, "show-sensitive") == 0) {
        otError error = otDatasetGetActiveTlvs(ins, &tlvs);
        if (error != OT_ERROR_NONE) err = ESP_ERR_NOT_FOUND;
        else {
            cJSON_AddNumberToObject(result, "length", tlvs.mLength);
            cJSON_AddBoolToObject(result, "present", true);
            if (strcmp(operation, "show-sensitive") == 0) add_hex(result, "tlvs", tlvs.mTlvs, tlvs.mLength);
        }
    } else if (strcmp(operation, "set") == 0 && tlvs_hex && esp_br_settings_parse_dataset_tlvs(tlvs_hex, &tlvs) &&
               esp_br_settings_valid_dataset(&tlvs, &parsed)) {
        const char *dataset_result = "failed";
        err = esp_br_settings_apply_dataset_locked(ins, &tlvs, &dataset_result) == OT_ERROR_NONE ? ESP_OK : ESP_FAIL;
        cJSON_AddStringToObject(result, "status", dataset_result);
    } else {
        err = ESP_ERR_INVALID_ARG;
    }
    esp_openthread_lock_release();
    console_print_json(result);
    return err;
}
