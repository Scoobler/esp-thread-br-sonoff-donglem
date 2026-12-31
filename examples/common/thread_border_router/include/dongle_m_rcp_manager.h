/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DONGLE_M_RCP_MANAGER_SCHEMA 2U
#define DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS 3U

typedef enum {
    DONGLE_M_RCP_REQUEST_AUTOMATIC = 0,
    DONGLE_M_RCP_REQUEST_EXPLICIT = 1,
} dongle_m_rcp_request_t;

typedef enum {
    DONGLE_M_RCP_TRANSACTION_NONE = 0,
    DONGLE_M_RCP_TRANSACTION_PENDING,
    DONGLE_M_RCP_TRANSACTION_ATTEMPTED,
    DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE,
    DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING,
    DONGLE_M_RCP_TRANSACTION_COMPLETE,
    DONGLE_M_RCP_TRANSACTION_EXHAUSTED,
} dongle_m_rcp_transaction_phase_t;

/* This one versioned record is committed as one NVS blob by the platform
 * adapter.  The manager never starts destructive work until an incremented
 * attempt count has been durably committed. */
typedef struct {
    uint32_t schema;
    uint8_t request;
    uint8_t phase;
    uint8_t attempts;
    uint8_t reserved;
    uint32_t last_error;
    uint32_t observed_baud;
    char bundle_sha256[65];
    char observed_version[96];
} dongle_m_rcp_transaction_t;

typedef struct {
    bool operational;
    uint32_t baud;
    char version[96];
} dongle_m_rcp_observation_t;

typedef struct {
    void *context;
    /* Return NOT_FOUND when no v2 manager record exists.  Returning
     * INVALID_VERSION is the safe legacy/corrupt-state reconciliation path. */
    esp_err_t (*load)(void *context, dongle_m_rcp_transaction_t *transaction);
    esp_err_t (*save)(void *context, const dongle_m_rcp_transaction_t *transaction);
    esp_err_t (*validate_bundle)(void *context, char sha256[65]);
    esp_err_t (*probe)(void *context, dongle_m_rcp_observation_t *observation);
    /* Exact post-install target declared by the currently validated bundle. */
    const char *expected_version;
    uint32_t expected_baud;
    /* Performs only the validated bootloader/XMODEM operation.  The manager
     * persists TRANSFER_COMPLETE and owns post-install Spinel verification. */
    esp_err_t (*install)(void *context);
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    /* Private validation checkpoint. Production builds omit this hook. */
    esp_err_t (*checkpoint)(void *context, const dongle_m_rcp_transaction_t *transaction,
                            dongle_m_rcp_transaction_phase_t phase);
#endif
} dongle_m_rcp_manager_ops_t;

/* Persist a one-shot explicit request before its caller acknowledges it or
 * restarts.  A deliberate request begins a fresh, bounded transaction. */
esp_err_t dongle_m_rcp_manager_request_install(const dongle_m_rcp_manager_ops_t *ops);

/* Retain any working supported RCP unless a persisted explicit request exists;
 * otherwise perform bounded automatic recovery. */
esp_err_t dongle_m_rcp_manager_start(const dongle_m_rcp_manager_ops_t *ops,
                                     dongle_m_rcp_observation_t *observation);

/* True only while the current boot is programming or verifying the radio. */
bool dongle_m_rcp_manager_is_active(void);

/* Shared exclusion for radio ownership and state-changing management paths.
 * Mutation holders must release on every exit path. */
bool dongle_m_rcp_manager_mutation_begin(void);
void dongle_m_rcp_manager_mutation_end(void);

/* Reserve idle management state for radio maintenance or a pending reboot. */
bool dongle_m_rcp_manager_exclusive_begin(void);
void dongle_m_rcp_manager_exclusive_end(void);

#ifdef __cplusplus
}
#endif
