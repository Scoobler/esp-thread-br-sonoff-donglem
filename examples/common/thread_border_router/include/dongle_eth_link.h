/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize and start the board-specific Ethernet link.
 *
 * Implementations register/bring up the ETH_DEF netif so dongle_m_network
 * can monitor ETHERNET_EVENT_* and IP_EVENT_ETH_* uniformly.
 */
esp_err_t dongle_eth_link_connect(void);

#ifdef __cplusplus
}
#endif
