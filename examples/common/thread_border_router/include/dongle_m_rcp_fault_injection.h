/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include "dongle_m_rcp_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION

esp_err_t dongle_m_rcp_fault_injection_init(void);
void dongle_m_rcp_fault_injection_wrap(dongle_m_rcp_manager_ops_t *ops);

#else

static inline esp_err_t dongle_m_rcp_fault_injection_init(void) { return ESP_OK; }
static inline void dongle_m_rcp_fault_injection_wrap(dongle_m_rcp_manager_ops_t *ops) { (void)ops; }

#endif

#ifdef __cplusplus
}
#endif
