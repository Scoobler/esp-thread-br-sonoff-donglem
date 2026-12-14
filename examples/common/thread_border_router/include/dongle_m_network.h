/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include "esp_err.h"
#include "esp_netif.h"

/* Selects and locks the Dongle-M infrastructure interface for this boot. */
esp_err_t dongle_m_network_select_backbone(esp_netif_t **backbone);

/* Starts runtime health monitoring after OpenThread Border Routing is ready. */
esp_err_t dongle_m_network_start_runtime_monitor(void);

/* Non-sensitive state for bounded USB restore readiness guidance. */
const char *dongle_m_network_state_name(void);
