/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include "dongle_m_rcp_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inactive Stage-3 persistence adapter.  A future board-profile activation
 * supplies these callbacks to the manager; this module has no startup caller. */
typedef struct {
    const char *namespace_name;
    const char *record_key;
    const char *legacy_schema_key;
} dongle_m_rcp_manager_nvs_t;

esp_err_t dongle_m_rcp_manager_nvs_load(void *context, dongle_m_rcp_transaction_t *transaction);
esp_err_t dongle_m_rcp_manager_nvs_save(void *context, const dongle_m_rcp_transaction_t *transaction);
/* Clear only the inactive embedded-manager record; historical recovery keys
 * and historical staged-DMPKG state are ignored by the embedded manager. */
esp_err_t dongle_m_rcp_manager_nvs_clear(void *context);

#ifdef __cplusplus
}
#endif
