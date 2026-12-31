/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_m_rcp_manager.h"

#include <stdatomic.h>
#include <string.h>

#define ACTIVE_BIT (1u << 31)
#define MUTATION_MASK (ACTIVE_BIT - 1u)
static atomic_uint s_ownership;

bool dongle_m_rcp_manager_is_active(void)
{
    return (atomic_load_explicit(&s_ownership, memory_order_acquire) & ACTIVE_BIT) != 0;
}

bool dongle_m_rcp_manager_mutation_begin(void)
{
    unsigned state = atomic_load_explicit(&s_ownership, memory_order_acquire);
    for (;;) {
        if ((state & ACTIVE_BIT) != 0 || (state & MUTATION_MASK) == MUTATION_MASK) return false;
        if (atomic_compare_exchange_weak_explicit(&s_ownership, &state, state + 1,
                                                  memory_order_acq_rel, memory_order_acquire)) return true;
    }
}

void dongle_m_rcp_manager_mutation_end(void)
{
    atomic_fetch_sub_explicit(&s_ownership, 1u, memory_order_release);
}

bool dongle_m_rcp_manager_exclusive_begin(void)
{
    unsigned expected = 0;
    return atomic_compare_exchange_strong_explicit(&s_ownership, &expected, ACTIVE_BIT,
                                                   memory_order_acq_rel, memory_order_acquire);
}

void dongle_m_rcp_manager_exclusive_end(void)
{
    atomic_store_explicit(&s_ownership, 0, memory_order_release);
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
           ops->probe != NULL && ops->install != NULL && ops->expected_version != NULL &&
           ops->expected_version[0] != '\0' && ops->expected_baud != 0;
}

static bool valid_request_ops(const dongle_m_rcp_manager_ops_t *ops)
{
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

/* Production Spinel NCP_VERSION format is "identifier; platform; build".
 * Validate exactly three nonempty fields and compare the identifier field,
 * allowing only horizontal whitespace around the semicolon delimiters. */
static bool post_update_identity_matches(const char *raw, const char *expected)
{
    if (raw == NULL || expected == NULL || expected[0] == '\0') return false;
    for (const unsigned char *p = (const unsigned char *)raw; *p; ++p)
        if (*p < 0x20 || *p > 0x7e) return false;
    const char *first = strchr(raw, ';');
    if (first == NULL || strchr(first + 1, ';') == NULL) return false;
    const char *second = strchr(first + 1, ';');
    if (strchr(second + 1, ';') != NULL) return false;
    const char *id_end = first;
    while (id_end > raw && (id_end[-1] == ' ' || id_end[-1] == '\t')) --id_end;
    size_t id_length = (size_t)(id_end - raw);
    if (id_length != strlen(expected) || memcmp(raw, expected, id_length) != 0) return false;
    for (size_t i = 0; i < id_length; ++i) {
        unsigned char ch = (unsigned char)raw[i];
        if (!(ch >= 'A' && ch <= 'Z') && !(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') &&
            ch != '_' && ch != '.' && ch != '/' && ch != '+' && ch != '-') return false;
    }
    const char *platform = first + 1;
    while (*platform == ' ' || *platform == '\t') ++platform;
    const char *platform_end = second;
    while (platform_end > platform && (platform_end[-1] == ' ' || platform_end[-1] == '\t')) --platform_end;
    const char *build = second + 1;
    while (*build == ' ' || *build == '\t') ++build;
    if (platform == platform_end || *build == '\0') return false;
    for (const char *p = build; *p; ++p) if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) return false;
    return true;
}

esp_err_t dongle_m_rcp_manager_request_install(const dongle_m_rcp_manager_ops_t *ops)
{
    char sha256[65];
    dongle_m_rcp_transaction_t transaction;
    if (!valid_request_ops(ops)) return ESP_ERR_INVALID_ARG;
    if (!dongle_m_rcp_manager_mutation_begin()) return ESP_ERR_INVALID_STATE;
    esp_err_t error = validate(ops, sha256);
    if (error == ESP_OK) {
        new_transaction(&transaction, DONGLE_M_RCP_REQUEST_EXPLICIT, sha256);
        error = ops->save(ops->context, &transaction);
    }
    dongle_m_rcp_manager_mutation_end();
    return error;
}

esp_err_t dongle_m_rcp_manager_start(const dongle_m_rcp_manager_ops_t *ops,
                                     dongle_m_rcp_observation_t *observation)
{
    dongle_m_rcp_transaction_t transaction;
    char sha256[65];
    bool transaction_present = false;
    bool owns_radio = false;
    esp_err_t state_error;
    esp_err_t error;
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
    } else if (state_error != ESP_ERR_NOT_FOUND) {
        transaction_present = false;
    }

    bool interrupted = transaction_present && transaction.phase != DONGLE_M_RCP_TRANSACTION_COMPLETE &&
                       transaction.phase != DONGLE_M_RCP_TRANSACTION_EXHAUSTED;
    bool installation_attempted = transaction_present && transaction.attempts != 0 &&
        (transaction.phase == DONGLE_M_RCP_TRANSACTION_ATTEMPTED ||
         transaction.phase == DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE ||
         transaction.phase == DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING);
    /* An explicit or interrupted transaction owns the radio before probing,
     * so management cannot clear/rewrite its durable attempt history. */
    if (interrupted) {
        if (!dongle_m_rcp_manager_exclusive_begin()) return ESP_ERR_INVALID_STATE;
        owns_radio = true;
    }
    probe_error = ops->probe(ops->context, observation);
    observation->operational = probe_error == ESP_OK;
    if (observation->operational && !interrupted) return ESP_OK;
    if (state_error != ESP_OK && state_error != ESP_ERR_NOT_FOUND) {
        error = observation->operational ? ESP_OK : state_error;
        goto done;
    }

    if (observation->operational && installation_attempted) {
        bool match = observation->baud == ops->expected_baud &&
                     post_update_identity_matches(observation->version, ops->expected_version);
        if (match) {
            record_observation(&transaction, observation);
            error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_COMPLETE, ESP_OK);
            goto done;
        }
        /* A responding but wrong target is not completion; retain the attempt
         * and continue through the existing bounded replacement policy. */
        observation->operational = false;
        probe_error = ESP_ERR_INVALID_RESPONSE;
    }

    if (!owns_radio) {
        if (!dongle_m_rcp_manager_exclusive_begin()) return ESP_ERR_INVALID_STATE;
        owns_radio = true;
    }
    error = validate(ops, sha256);
    if (error != ESP_OK) goto done;
    if (!transaction_present) {
        new_transaction(&transaction, DONGLE_M_RCP_REQUEST_AUTOMATIC, sha256);
        error = ops->save(ops->context, &transaction);
        if (error != ESP_OK) goto done;
    }
    if (strcmp(transaction.bundle_sha256, sha256) != 0) {
        new_transaction(&transaction, (dongle_m_rcp_request_t)transaction.request, sha256);
        error = ops->save(ops->context, &transaction);
        if (error != ESP_OK) goto done;
    }
    if (transaction.attempts >= DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS) {
        (void)persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_EXHAUSTED, ESP_ERR_INVALID_STATE);
        error = ESP_ERR_INVALID_STATE;
        goto done;
    }

    transaction.attempts++;
    error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_ATTEMPTED, ESP_OK);
    if (error != ESP_OK) goto done;
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    error = checkpoint(ops, &transaction, DONGLE_M_RCP_TRANSACTION_ATTEMPTED);
    if (error != ESP_OK) goto done;
#endif
    error = ops->install(ops->context);
    if (error != ESP_OK) {
        (void)persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING, error);
        goto done;
    }
    error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE, ESP_OK);
    if (error != ESP_OK) goto done;
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    error = checkpoint(ops, &transaction, DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE);
    if (error != ESP_OK) goto done;
#endif
    memset(observation, 0, sizeof(*observation));
    error = ops->probe(ops->context, observation);
    observation->operational = error == ESP_OK;
    if (error != ESP_OK || observation->baud != ops->expected_baud ||
        !post_update_identity_matches(observation->version, ops->expected_version)) {
        if (error == ESP_OK) error = ESP_ERR_INVALID_RESPONSE;
        observation->operational = false;
        (void)persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING, error);
        goto done;
    }
    record_observation(&transaction, observation);
    error = persist(ops, &transaction, DONGLE_M_RCP_TRANSACTION_COMPLETE, ESP_OK);

done:
    if (owns_radio) dongle_m_rcp_manager_exclusive_end();
    return error;
}
