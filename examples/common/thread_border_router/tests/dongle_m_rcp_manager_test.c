/* Native host harness for the production common embedded-RCP manager. */

#include <assert.h>
#include <string.h>

#include "dongle_m_rcp_manager.h"

typedef struct {
    esp_err_t load_error;
    esp_err_t save_error;
    esp_err_t validation_error;
    esp_err_t probe_error;
    esp_err_t install_error;
    bool have_record;
    bool become_operational_after_install;
    const char *installed_version;
    uint32_t installed_baud;
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    esp_err_t checkpoint_error;
    unsigned int checkpoints;
    bool attempt_was_durable;
#endif
    unsigned int saves;
    unsigned int installs;
    dongle_m_rcp_transaction_t record;
} fake_t;

static esp_err_t load(void *context, dongle_m_rcp_transaction_t *record)
{
    fake_t *fake = context;
    if (fake->load_error != ESP_OK) return fake->load_error;
    if (!fake->have_record) return ESP_ERR_NOT_FOUND;
    *record = fake->record;
    return ESP_OK;
}

static esp_err_t save(void *context, const dongle_m_rcp_transaction_t *record)
{
    fake_t *fake = context;
    fake->saves++;
    if (fake->save_error != ESP_OK) return fake->save_error;
    if (record->phase == DONGLE_M_RCP_TRANSACTION_ATTEMPTED) {
        assert(dongle_m_rcp_manager_is_active());
        assert(!dongle_m_rcp_manager_mutation_begin());
    }
    fake->record = *record;
    fake->have_record = true;
    return ESP_OK;
}

static esp_err_t validate(void *context, char sha256[65])
{
    fake_t *fake = context;
    if (fake->validation_error != ESP_OK) return fake->validation_error;
    memset(sha256, 'a', 64);
    sha256[64] = '\0';
    return ESP_OK;
}

static esp_err_t probe(void *context, dongle_m_rcp_observation_t *observation)
{
    fake_t *fake = context;
    esp_err_t error = fake->probe_error;
    if (fake->become_operational_after_install && fake->installs != 0) error = ESP_OK;
    if (error == ESP_OK) {
        observation->baud = (fake->installs || fake->installed_version) ? (fake->installed_baud ? fake->installed_baud : 115200) : 460800;
        strcpy(observation->version, (fake->installs || fake->installed_version) ? (fake->installed_version ? fake->installed_version : "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49") : "SL-OPENTHREAD/2.4.5.0; EFR32; Sep 23 2026 16:29:49");
    }
    return error;
}

static esp_err_t install(void *context)
{
    fake_t *fake = context;
    assert(dongle_m_rcp_manager_is_active());
    assert(!dongle_m_rcp_manager_mutation_begin());
    fake->installs++;
    return fake->install_error;
}

#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
static esp_err_t checkpoint(void *context, const dongle_m_rcp_transaction_t *record,
                            dongle_m_rcp_transaction_phase_t phase)
{
    fake_t *fake = context;
    fake->checkpoints++;
    if (phase == DONGLE_M_RCP_TRANSACTION_ATTEMPTED) {
        /* The production manager invokes this only after save() committed. */
        fake->attempt_was_durable = fake->have_record && fake->record.phase == phase &&
                                    fake->record.attempts == record->attempts;
    }
    return fake->checkpoint_error;
}
#endif

static void init_ops(fake_t *fake, dongle_m_rcp_manager_ops_t *manager)
{
    *manager = (dongle_m_rcp_manager_ops_t){.context = fake, .load = load, .save = save, .validate_bundle = validate,
                                            .probe = probe, .expected_version = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4",
                                            .expected_baud = 115200, .install = install};
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    manager->checkpoint = checkpoint;
#endif
}

static void test_retains_working_rcps(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_OK};
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(observation.baud == 460800 && fake.installs == 0 && fake.saves == 0);
}

static void test_explicit_replaces_same_or_newer(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_OK, .become_operational_after_install = true};
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    dongle_m_rcp_observation_t observation;
    assert(dongle_m_rcp_manager_request_install(&manager) == ESP_OK);
    assert(fake.record.request == DONGLE_M_RCP_REQUEST_EXPLICIT);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(fake.installs == 1 && fake.record.phase == DONGLE_M_RCP_TRANSACTION_COMPLETE);
    assert(observation.baud == 115200);
}

static void test_request_needs_no_install_callback(void)
{
    fake_t fake = {.load_error = ESP_OK};
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    manager.load = NULL;
    manager.probe = NULL;
    manager.install = NULL;
    assert(dongle_m_rcp_manager_request_install(&manager) == ESP_OK);
    assert(fake.record.request == DONGLE_M_RCP_REQUEST_EXPLICIT);
    assert(fake.record.phase == DONGLE_M_RCP_TRANSACTION_PENDING);
}

static void test_auto_recovery_and_no_repeat_after_completion(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .become_operational_after_install = true};
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(fake.installs == 1 && fake.record.attempts == 1);
    assert(!dongle_m_rcp_manager_is_active());
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(fake.installs == 1);
}

static void test_attempt_is_persisted_before_install(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .install_error = ESP_ERR_TIMEOUT};
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_TIMEOUT);
    assert(fake.installs == 1 && fake.record.attempts == 1);
    assert(!dongle_m_rcp_manager_is_active());
    assert(fake.record.phase == DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING);
}

static void test_exhaustion_survives_reboots(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .install_error = ESP_ERR_TIMEOUT};
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    for (unsigned int attempt = 0; attempt < DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS; attempt++)
        assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_TIMEOUT);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_STATE);
    assert(fake.installs == DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS);
    assert(fake.record.phase == DONGLE_M_RCP_TRANSACTION_EXHAUSTED);
}


static void test_wrong_post_install_identity_and_baud_remain_retryable(void)
{
    const char *versions[] = {
        "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4-extra; EFR32; Sep 23 2026 16:29:49",
        "XSL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49",
        "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4"
    };
    for (size_t i = 0; i < sizeof(versions) / sizeof(versions[0]); ++i) {
        fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND,
                       .become_operational_after_install = true, .installed_version = versions[i]};
        dongle_m_rcp_manager_ops_t manager; dongle_m_rcp_observation_t observation;
        init_ops(&fake, &manager);
        assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_RESPONSE);
        assert(fake.record.attempts == 1 && fake.record.phase == DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING);
        assert(!dongle_m_rcp_manager_is_active());
        if (i == 0) {
            assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_RESPONSE);
            assert(fake.record.attempts == 2 && fake.record.phase == DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING);
        }
    }
    fake_t wrong_baud = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND,
                         .become_operational_after_install = true, .installed_baud = 460800};
    dongle_m_rcp_manager_ops_t manager; dongle_m_rcp_observation_t observation;
    init_ops(&wrong_baud, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_RESPONSE);
    assert(wrong_baud.record.attempts == 1 && wrong_baud.record.phase == DONGLE_M_RCP_TRANSACTION_VERIFY_PENDING);
}


static void test_mutation_ownership_blocks_manager_transition(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .become_operational_after_install = true};
    dongle_m_rcp_manager_ops_t manager; dongle_m_rcp_observation_t observation;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_mutation_begin());
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_STATE);
    assert(fake.installs == 0 && fake.saves == 0);
    dongle_m_rcp_manager_mutation_end();
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(fake.installs == 1);
}

static void test_integrity_nvs_and_legacy_fail_closed(void)
{
    dongle_m_rcp_observation_t observation;
    fake_t bad_bundle = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .validation_error = ESP_ERR_INVALID_CRC};
    fake_t write_failure = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .save_error = ESP_FAIL};
    fake_t legacy = {.load_error = ESP_ERR_INVALID_VERSION, .probe_error = ESP_ERR_NOT_FOUND};
    fake_t corrupt_but_working = {.load_error = ESP_ERR_INVALID_VERSION, .probe_error = ESP_OK};
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&bad_bundle, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_CRC && !bad_bundle.installs);
    init_ops(&write_failure, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_FAIL && !write_failure.installs);
    init_ops(&legacy, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_VERSION && !legacy.installs);
    init_ops(&corrupt_but_working, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK && !corrupt_but_working.installs);
}

static void test_interrupted_completion_reconciles_by_probe(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_OK, .have_record = true,
                   .installed_version = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49"};
    fake.record.schema = DONGLE_M_RCP_MANAGER_SCHEMA;
    fake.record.phase = DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE;
    fake.record.attempts = 1;
    memset(fake.record.bundle_sha256, 'a', 64);
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(fake.installs == 0 && fake.record.phase == DONGLE_M_RCP_TRANSACTION_COMPLETE); /* Verified interrupted install is reconciled without retransmission. */
}

#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
static void test_checkpoint_is_after_durable_attempt(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND,
                   .checkpoint_error = ESP_ERR_INVALID_STATE, .install_error = ESP_OK};
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_ERR_INVALID_STATE);
    assert(fake.checkpoints == 1 && fake.attempt_was_durable && fake.installs == 0);
    assert(fake.record.phase == DONGLE_M_RCP_TRANSACTION_ATTEMPTED && fake.record.attempts == 1);
}

static void test_explicit_request_is_a_fresh_transaction(void)
{
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_ERR_NOT_FOUND, .have_record = true};
    fake.record.schema = DONGLE_M_RCP_MANAGER_SCHEMA;
    fake.record.request = DONGLE_M_RCP_REQUEST_AUTOMATIC;
    fake.record.phase = DONGLE_M_RCP_TRANSACTION_EXHAUSTED;
    fake.record.attempts = DONGLE_M_RCP_MANAGER_MAX_ATTEMPTS;
    memset(fake.record.bundle_sha256, 'a', 64);
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_request_install(&manager) == ESP_OK);
    assert(fake.record.request == DONGLE_M_RCP_REQUEST_EXPLICIT);
    assert(fake.record.phase == DONGLE_M_RCP_TRANSACTION_PENDING && fake.record.attempts == 0);
}
#endif

int main(void)
{
    assert(dongle_m_rcp_manager_mutation_begin());
    assert(!dongle_m_rcp_manager_exclusive_begin());
    dongle_m_rcp_manager_mutation_end();
    assert(dongle_m_rcp_manager_exclusive_begin());
    assert(!dongle_m_rcp_manager_mutation_begin());
    assert(!dongle_m_rcp_manager_exclusive_begin());
    dongle_m_rcp_manager_exclusive_end();
    test_retains_working_rcps();
    test_explicit_replaces_same_or_newer();
    test_request_needs_no_install_callback();
    test_auto_recovery_and_no_repeat_after_completion();
    test_attempt_is_persisted_before_install();
    test_wrong_post_install_identity_and_baud_remain_retryable();
    test_mutation_ownership_blocks_manager_transition();
    test_exhaustion_survives_reboots();
    test_integrity_nvs_and_legacy_fail_closed();
    test_interrupted_completion_reconciles_by_probe();
#if CONFIG_ESP_BR_DONGLE_M_RCP_FAULT_INJECTION
    test_checkpoint_is_after_durable_attempt();
    test_explicit_request_is_a_fresh_transaction();
#endif
    return 0;
}
