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
        observation->baud = fake->installs ? 115200 : 460800;
        strcpy(observation->version, fake->installs ? "SL-OPENTHREAD/2.4.4.0" : "SL-OPENTHREAD/2.4.5.0");
    }
    return error;
}

static esp_err_t install(void *context)
{
    fake_t *fake = context;
    fake->installs++;
    return fake->install_error;
}

static void init_ops(fake_t *fake, dongle_m_rcp_manager_ops_t *manager)
{
    *manager = (dongle_m_rcp_manager_ops_t){.context = fake, .load = load, .save = save, .validate_bundle = validate,
                                            .probe = probe, .install = install};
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
    fake_t fake = {.load_error = ESP_OK, .probe_error = ESP_OK, .have_record = true};
    fake.record.schema = DONGLE_M_RCP_MANAGER_SCHEMA;
    fake.record.phase = DONGLE_M_RCP_TRANSACTION_TRANSFER_COMPLETE;
    fake.record.attempts = 1;
    memset(fake.record.bundle_sha256, 'a', 64);
    dongle_m_rcp_observation_t observation;
    dongle_m_rcp_manager_ops_t manager;
    init_ops(&fake, &manager);
    assert(dongle_m_rcp_manager_start(&manager, &observation) == ESP_OK);
    assert(fake.installs == 0); /* An interrupted transfer is never repeated merely because it was recorded. */
}

int main(void)
{
    test_retains_working_rcps();
    test_explicit_replaces_same_or_newer();
    test_request_needs_no_install_callback();
    test_auto_recovery_and_no_repeat_after_completion();
    test_attempt_is_persisted_before_install();
    test_exhaustion_survives_reboots();
    test_integrity_nvs_and_legacy_fail_closed();
    test_interrupted_completion_reconciles_by_probe();
    return 0;
}
