/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_manager.h"

#include <string.h>
#include <stdatomic.h>

static atomic_bool s_programming_active;

bool dongle_m_rcp_manager_is_active(void)
{
    return atomic_load_explicit(&s_programming_active, memory_order_acquire);
}

#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
static esp_err_t checkpoint(const dongle_m_rcp_manager_ops_t *ops,
                            const dongle_m_rcp_transaction_t *transaction,
                            dongle_m_rcp_transaction_phase_t phase)
{
    return ops->checkpoint == NULL ? ESP_OK : ops->checkpoint(ops->context, transaction, phase);
}
#endif

static bool valid_ops(const dongle_m_rcp_manager_ops_t *ops)
{
    return ops != NULL && ops->load != NULL && ops->save != NULL && ops->validate_bundle != NULL &&
           ops->probe != NULL && ops->install != NULL;
}

static bool valid_request_ops(const dongle_m_rcp_manager_ops_t *ops)
{
    /* Recording an inactive future request neither probes nor installs.  Keep
     * this deliberately smaller than the activated manager contract. */
    return ops != NULL && ops->save != NULL && ops->validate_bundle != NULL;
}

static void new_transaction(dongle_m_rcp_transaction_t *transaction, dongle_m_rcp_request_t request,
                            const char sha256[65])
{
    memset(transaction, 0, sizeof(*transaction));
    transaction->schema = DONGLE_M_RCP_MANAGER_SCHEMA;
    transaction->request = request;
    transaction->phase = DONGLE_M_RCP_TRANSACTION_PENDING;
    memcpy(transaction->bundle_sha256, sha256, sizeof(transaction->bundle_sha256));
}

static esp_err_t validate(const dongle_m_rcp_manager_ops_t *ops, char sha256[65])
{
    memset(sha256, 0, 65);
    esp_err_t error = ops->validate_bundle(ops->context, sha256);
    return error == ESP_OK && sha256[0] != '\0' ? ESP_OK : (error == ESP_OK ? ESP_ERR_INVALID_CRC : error);
}

static esp_err_t persist(const dongle_m_rcp_manager_ops_t *ops, dongle_m_rcp_transaction_t *transaction,
                         dongle_m_rcp_transaction_phase_t phase, esp_err_t error)
{
    transaction->phase = phase;
    transaction->last_error = (uint32_t)error;
    return ops->save(ops->context, transaction);
}

static void record_observation(dongle_m_rcp_transaction_t *transaction,
                               const dongle_m_rcp_observation_t *observation)
{
    transaction->observed_baud = observation->baud;
    strncpy(transaction->observed_version, observation->version, sizeof(transaction->observed_version) - 1);
    transaction->observed_version[sizeof(transaction->observed_version) - 1] = '\0';
}

esp_err_t dongle_m_rcp_manager_request_install(const dongle_m_rcp_manager_ops_t *ops)
{
    char sha256[65];
    dongle_m_rcp_transaction_t transaction;
    if (!valid_request_ops(ops)) return ESP_ERR_INVALID_ARG;
    esp_err_t error = validate(ops, sha256);
    if (error != ESP_OK) return error;
    new_transaction(&transaction, DONGLE_M_RCP_REQUEST_EXPLICIT, sha256);
    return ops->save(ops->context, &transaction);
}

esp_err_t dongle_m_rcp_manager_start(const dongle_m_rcp_manager_ops_t *ops,
                                     dongle_m_rcp_observation_t *observation)
{
    dongle_m_rcp_transaction_t transaction;
    char sha256[65];
    bool transaction_present = false;
    bool explicit_request = false;
    esp_err_t state_error;
    esp_err_t probe_error;

    if (!valid_ops(ops) || observation == NULL) return ESP_ERR_INVALID_ARG;
    memset(observation, 0, sizeof(*observation));
    state_error = ops->load(ops->context, &transaction);
    if (state_error == ESP_OK) {
        if (transaction.schema != DONGLE_M_RCP_MANAGER_SCHEMA ||
            transaction.request > DONGLE_M_RCP_REQUEST_EXPLICIT ||
            transaction.phase > DONGLE_M_RCP_TRANSACTION_EXHAUSTED ||
            transaction.attempts > DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS) return ESP_ERR_INVALID_VERSION;
        transaction_present = true;
        explicit_request = transaction.request == DONGLE_M_RCP_REQUEST_EXPLICIT &&
                           transaction.phase != DONGLE_M_RCP_TRANSACTION_COMPLETE;
    } else if (state_error != ESP_ERR_NOT_FOUND) {
        /* A healthy RCP is still usable if historical/corrupt persistence is
         * unreadable; it must never unlock an unbounded automatic retry. */
        transaction_present = false;
    }

    probe_error = ops->probe(ops->context, observation);
    observation->operational = probe_error == ESP_OK;
    if (observation->operational && !explicit_request) {
        return ESP_OK;
    }

    if (state_error != ESP_OK && state_error != ESP_ERR_NOT_FOUND) return state_error;
    if (transaction_present && transaction.phase == DONGLE_M_RCP_TRANSACTION_COMPLETE && !explicit_request) {
        return probe_error == ESP_OK ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    esp_err_t error = validate(ops, sha256);
    if (error != ESP_OK) return error;

    if (!transaction_present) {
        new_transaction(&transaction, DONGLE_M_RCP_REQUEST_AUTOMATIC, sha256);
        error = ops->save(ops->context, &transaction);
        if (error != ESP_OK) return error;
    }
    if (strcmp(transaction.bundle_sha256, sha256) != 0) {
        /* The embedded bundle changed only with a new firmware build.  Do not
         * silently carry an old transaction across it. */
        new_transaction(&transaction, (dongle_m_rcp_request_t)transaction.request, sha256);
        error = ops->save(ops->context, &transaction);
        if (error != ESP_OK) return error;
    }
    if (transaction.attempts >= DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS) {
        (void)persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_EXHAUSTED, ESP_ERR_INVALID_STATE);
        return ESP_ERR_INVALID_STATE;
    }

    /* A retained transfer-complete record is intentionally re-probed above.
     * If it is still not working the next transfer consumes another already
     * bounded attempt; the tiny window between MG24 completion and this write
     * is inherently ambiguous and is never treated as proof of installation. */
    transaction.attempts++;
    error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_ATTEMPTED, ESP_OK);
    if (error != ESP_OK) return error;
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    error = checkpoint(ops, &transaction, DONGLE_M_RCP_TRANSACTION_ATTEMPTED);
    if (error != ESP_OK) return error;
#endif
    atomic_store_explicit(&s_programming_active, true, memory_order_release);
    error = ops->install(ops->context);
    if (error != ESP_OK) {
        (void)persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING, error);
        atomic_store_explicit(&s_programming_active, false, memory_order_release);
        return error;
    }
    error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE, ESP_OK);
    if (error != ESP_OK) {
        atomic_store_explicit(&s_programming_active, false, memory_order_release);
        return error;
    }
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    error = checkpoint(ops, &transaction, DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE);
    if (error != ESP_OK) {
        atomic_store_explicit(&s_programming_active, false, memory_order_release);
        return error;
    }
#endif
    memset(observation, 0, sizeof(*observation));
    error = ops->probe(ops->context, observation);
    observation->operational = error == ESP_OK;
    if (error != ESP_OK) {
        (void)persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING, error);
        atomic_store_explicit(&s_programming_active, false, memory_order_release);
        return error;
    }
    record_observation(&transaction, observation);
    error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_COMPLETE, ESP_OK);
    atomic_store_explicit(&s_programming_active, false, memory_order_release);
    return error;
}
