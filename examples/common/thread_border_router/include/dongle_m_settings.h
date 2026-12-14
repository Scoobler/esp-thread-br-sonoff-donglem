/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include <stdbool.h>
#include "esp_netif.h"
#include "dongle_m_rcp_manager.h"

typedef struct cJSON cJSON;

typedef enum {
    DONGLE_M_NETMODE_AUTO = 0,
    DONGLE_M_NETMODE_ETHERNET = 1,
    DONGLE_M_NETMODE_WIFI = 2,
} dongle_m_netmode_t;

/* Loads the NVS device settings, applies the mDNS hostname and registers the "dongle" console command. */
void dongle_m_settings_init(void);

/* Network mode for this boot; changes made on the console apply after a reboot. */
dongle_m_netmode_t dongle_m_settings_netmode(void);

/* Uses a configured hostname as DHCP hostname; leaves the ESP-IDF default otherwise. */
void dongle_m_settings_apply_dhcp_hostname(esp_netif_t *netif);

/* Callbacks used by the portable v1 backup format; values remain in the `br` namespace. */
esp_err_t dongle_m_settings_backup(cJSON *section);
esp_err_t dongle_m_settings_restore(const cJSON *section, cJSON *warnings, bool apply);

/* Cache the verified startup observation; never probes UART1 from diagnostics. */
void dongle_m_settings_cache_rcp(const dongle_m_rcp_observation_t *observation);
void dongle_m_settings_note_rcp_fault_hold(void);
bool dongle_m_settings_in_rcp_fault_hold(void);
bool dongle_m_settings_add_rcp_status(cJSON *result);
bool dongle_m_settings_rcp_update_active(void);

/* Persist the existing controlled-startup explicit RCP update request. */
esp_err_t dongle_m_settings_request_rcp_update(void);

/* Read-only USB-safe board settings; credentials and datasets are excluded. */
bool dongle_m_settings_add_usb_readonly(cJSON *result);
